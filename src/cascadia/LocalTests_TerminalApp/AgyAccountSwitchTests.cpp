// Licensed under the MIT license.
#include "pch.h"

#include "../TerminalApp/AgyAccountStore.h"
#include "../TerminalApp/AgyQuota.h"
#include "../TerminalApp/AgyAccountSwitch.h"
#include "../TerminalApp/WorkspaceAgentResume.h"
#include "../TerminalApp/WorkspaceLiveQuota.h"
#include "../TerminalApp/WorkspaceProxyConfig.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincred.h>
#include <dpapi.h>
#include <fstream>

#pragma comment(lib, "ws2_32.lib")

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
            int Deletes = 0;
            int FailedReadsAfterWrite = 0;
            bool FailWrites = false;

            std::optional<std::wstring> Read() override
            {
                if (Writes > 0 && FailedReadsAfterWrite > 0)
                {
                    --FailedReadsAfterWrite;
                    throw std::runtime_error("readback failed");
                }
                return Value;
            }

            void Clear() override
            {
                Value.reset();
                ++Deletes;
            }

            void Write(const std::wstring_view value) override
            {
                if (FailWrites)
                {
                    throw std::runtime_error("write failed");
                }
                Value = std::wstring{ value };
                ++Writes;
            }
        };

        struct TestDirectory
        {
            TestDirectory()
            {
                static std::atomic<uint64_t> counter{ 0 };
                Path = std::filesystem::temp_directory_path() /
                       fmt::format(L"dubhe-agy-test-{}-{}-{}", GetCurrentProcessId(), GetTickCount64(), ++counter);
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

        void WriteStoreFixture(const std::filesystem::path& path, const std::string& json)
        {
            DATA_BLOB plain{ static_cast<DWORD>(json.size()), reinterpret_cast<BYTE*>(const_cast<char*>(json.data())) };
            DATA_BLOB encrypted{};
            THROW_IF_WIN32_BOOL_FALSE(CryptProtectData(&plain, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &encrypted));
            const auto cleanup = wil::scope_exit([&]() noexcept { LocalFree(encrypted.pbData); });
            std::ofstream out{ path, std::ios::binary };
            out << "DUBHEAGY1";
            out.write(reinterpret_cast<const char*>(encrypted.pbData), encrypted.cbData);
            VERIFY_IS_TRUE(out.good());
        }

        bool HasAccount(const AccountList& list, std::wstring_view id)
        {
            return std::ranges::any_of(list.Accounts, [&](const auto& account) { return account.Id == id; });
        }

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
            env.Manager.List();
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
            env.Manager.List();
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
            env.Manager.List();

            const auto writes = env.Login->Writes;
            env.Manager.RemoveAccount(L"bob");
            VERIFY_ARE_EQUAL(1u, env.Manager.List().Accounts.size());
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
            env.Manager.List();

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
            const auto path = directory.Path / L"agy-accounts.json";
            {
                AccountManager manager{ path, login };
                login->Value = MakeCredential("alice", "a1", "refresh-alice");
                manager.List();
                login->Value = MakeCredential("bob", "b1", "refresh-bob");
                manager.List();
            }
            login->Value.reset();
            const auto saved = AccountManager{ path, login }.List();
            VERIFY_ARE_EQUAL(2u, saved.Accounts.size());
            VERIFY_IS_FALSE(saved.Current.has_value());
        }

        TEST_METHOD(ValidV1QuarantinesRecoverWithoutUndoingNewerDeletions)
        {
            ManagerFixture env;
            const auto path = env.Directory.Path / L"agy-accounts.json";
            const auto entry = [](const char* id, const char* refresh) {
                return fmt::format(R"({{"sub":"{}","credential":{}}})", id,
                                   winrt::to_string(winrt::hstring{ MakeCredential(id, "a", refresh) }));
            };
            WriteStoreFixture(path.wstring() + L".bad-1000000000",
                              fmt::format(R"({{"version":1,"accounts":[{},{},{}]}})", entry("alice", "old"), entry("bob", "b"), entry("removed", "r")));
            WriteStoreFixture(path, fmt::format(R"({{"version":1,"accounts":[{}],"dismissed":["removed"]}})", entry("alice", "new")));
            const auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(2u, list.Accounts.size());
            VERIFY_IS_TRUE(HasAccount(list, L"bob"));
            VERIFY_IS_FALSE(HasAccount(list, L"removed"));
            VERIFY_IS_TRUE(SwitchTo(*env.Manager.BeginSwitch(), L"alice") == SwitchResult::Switched);
            VERIFY_IS_TRUE(ParseCredential(*env.Login->Value)->RefreshToken == L"new");
        }

        TEST_METHOD(SaveFailureIsRetriedBeforeReplacingTheLiveCredential)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a", "ra");
            env.Manager.List();
            env.Login->Value = MakeCredential("bob", "b", "rb");
            const auto path = env.Directory.Path / L"agy-accounts.json";
            wil::unique_hfile blocker{ CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
            VERIFY_IS_TRUE(static_cast<bool>(blocker));
            VERIFY_THROWS(SwitchTo(*env.Manager.BeginSwitch(), L"alice"), wil::ResultException);
            VERIFY_ARE_EQUAL(0, env.Login->Writes);
            blocker.reset();
            VERIFY_IS_TRUE(SwitchTo(*env.Manager.BeginSwitch(), L"alice") == SwitchResult::Switched);
            env.Login->Value.reset();
            AccountManager reopened{ path, env.Login };
            VERIFY_IS_TRUE(HasAccount(reopened.List(), L"bob"));
        }

        TEST_METHOD(IndependentManagersMergeChangesAndObserveDeletions)
        {
            ManagerFixture env;
            AccountManager other{ env.Directory.Path / L"agy-accounts.json", env.Login };
            env.Login->Value = MakeCredential("alice", "a", "ra");
            other.List();
            env.Manager.List();
            env.Login->Value = MakeCredential("bob", "b", "rb");
            other.List();
            env.Login->Value = MakeCredential("charlie", "c", "rc");
            const auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(3u, list.Accounts.size());
            other.RemoveAccount(L"bob");
            VERIFY_IS_FALSE(HasAccount(env.Manager.List(), L"bob"));
        }

        TEST_METHOD(LegacySubjectsWithTheSameEmailStayDistinct)
        {
            ManagerFixture env;
            const auto cred = [](const char* sub, const char* refresh) {
                return fmt::format(LR"({{"token":{{"refresh_token":"{}"}},"id_token":"{}"}})", Widen(refresh), MakeIdToken(sub, "shared@example.com"));
            };
            env.Login->Value = cred("first", "r1");
            env.Manager.List();
            env.Login->Value = cred("second", "r2");
            const auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(2u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current == L"second");
        }

        TEST_METHOD(ExplicitLoginDetectsKnownAndRemovedAccountsButIgnoresAccessRenewal)
        {
            ManagerFixture env;
            const auto a = MakeCredential("alice", "a1", "ra");
            const auto b = MakeCredential("bob", "b1", "rb");
            env.Login->Value = b;
            env.Manager.List();
            env.Login->Value = a;
            const auto first = env.Manager.StartLogin();
            VERIFY_IS_FALSE(env.Login->Value.has_value());
            VERIFY_IS_TRUE(env.Manager.PollLogin(first) == LoginStatus::Waiting);
            env.Login->Value = MakeCredential("alice", "a2", "ra");
            VERIFY_IS_TRUE(env.Manager.PollLogin(first) == LoginStatus::Waiting);
            env.Login->Value = b;
            VERIFY_IS_TRUE(env.Manager.PollLogin(first) == LoginStatus::Added);
            env.Manager.RemoveAccount(L"bob");
            env.Login->Value = a;
            const auto second = env.Manager.StartLogin();
            env.Login->Value = b;
            VERIFY_IS_TRUE(env.Manager.PollLogin(second) == LoginStatus::Added);
            VERIFY_IS_TRUE(HasAccount(env.Manager.List(), L"bob"));
        }

        TEST_METHOD(CancelCloseAndTimeoutRestoreOnlyAnEmptyLogin)
        {
            TestDirectory directory;
            const auto path = directory.Path / L"accounts.dat";
            auto login = std::make_shared<MemoryLogin>();
            const auto original = MakeCredential("alice", "a", "ra");
            const auto replacement = MakeCredential("bob", "b", "rb");
            login->Value = original;
            {
                AccountManager manager{ path, login };
                const auto first = manager.StartLogin();
                const auto second = manager.StartLogin();
                manager.CancelLogin(first);
                VERIFY_IS_FALSE(login->Value.has_value());
                manager.CancelLogin(second);
                VERIFY_IS_TRUE(login->Value == original);
                const auto third = manager.StartLogin();
                login->Value = replacement;
                manager.CancelLogin(third);
                VERIFY_IS_TRUE(login->Value == replacement);
                manager.StartLogin();
            }
            VERIFY_IS_TRUE(login->Value == replacement);
            login->Value.reset();
            WriteStoreFixture(path, R"({"version":2,"accounts":[],"pending_login":{"id":"expired","restore":"old-native-value","owner":0,"expires_at":1}})");
            AccountManager recovered{ path, login };
            VERIFY_IS_TRUE(recovered.PollLogin(L"expired") == LoginStatus::Ended);
            VERIFY_IS_TRUE(login->Value == L"old-native-value");
        }

        TEST_METHOD(ReauthenticationChecksTheRequestedIdentity)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a", "ra");
            env.Manager.List();
            const auto flow = env.Manager.StartLogin(L"alice");
            env.Login->Value = MakeCredential("bob", "b", "rb");
            VERIFY_IS_TRUE(env.Manager.PollLogin(flow) == LoginStatus::WrongAccount);
            VERIFY_IS_TRUE(env.Manager.List().Current == L"bob");
            const auto retry = env.Manager.StartLogin(L"alice");
            env.Login->Value = MakeCredential("alice", "new", "ra");
            VERIFY_IS_TRUE(env.Manager.PollLogin(retry) == LoginStatus::Added);
        }

        TEST_METHOD(DesktopSyncFailureCanResumeAfterRestartWithoutAnotherCredentialWrite)
        {
            TestDirectory directory;
            auto login = std::make_shared<MemoryLogin>();
            AgyPaths paths{ directory.Path / L"standalone", directory.Path / L"scope", {} };
            const auto path = directory.Path / L"accounts.dat";
            std::ofstream{ paths.StandaloneToken } << "old";
            std::ofstream{ paths.DesktopScope } << "cached";
            {
                AccountManager manager{ path, login, paths };
                login->Value = MakeCredential("alice", "a", "ra");
                manager.List();
                login->Value = MakeCredential("bob", "b", "rb");
                manager.List();
                wil::unique_hfile blocker{ CreateFileW(paths.DesktopScope.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr) };
                VERIFY_IS_TRUE(static_cast<bool>(blocker));
                VERIFY_THROWS(SwitchTo(*manager.BeginSwitch(), L"alice"), wil::ResultException);
                VERIFY_IS_TRUE(manager.List().SwitchIncomplete);
                VERIFY_ARE_EQUAL(1, login->Writes);
            }
            login->Value = MakeCredential("alice", "renewed", "ra2");
            AccountManager reopened{ path, login, paths };
            VERIFY_IS_TRUE(SwitchTo(*reopened.BeginSwitch(), L"alice") == SwitchResult::AlreadyCurrent);
            VERIFY_ARE_EQUAL(1, login->Writes);
            VERIFY_IS_FALSE(reopened.List().SwitchIncomplete);
            VERIFY_IS_FALSE(std::filesystem::exists(paths.DesktopScope));
            std::ifstream token{ paths.StandaloneToken };
            const std::string json{ std::istreambuf_iterator<char>{ token }, std::istreambuf_iterator<char>{} };
            VERIFY_IS_TRUE(ParseCredential(winrt::to_hstring(json))->RefreshToken == L"ra2");
        }

        TEST_METHOD(QuotaParsesOnlyKnownBucketsWithNumericRemainingFractions)
        {
            const auto output = R"({"status":"SUCCESS","command":{"data":{"groups":[{"buckets":[
                {"id":"3p-weekly","remaining_fraction":0},{"id":"gemini-5h","remaining_fraction":0.75,"reset_time":"2026-12-01T00:00:00Z"},
                {"id":"future","remaining_fraction":1},{"id":"3p-5h"},{"id":"gemini-weekly","remaining_fraction":1.2}]}]}}})";
            const auto tiers = ParseAgyUsage(output);
            VERIFY_ARE_EQUAL(3u, tiers.size());
            VERIFY_IS_TRUE(tiers[0].Id == L"gemini-5h" && tiers[0].RemainingFraction == 0.75);
            VERIFY_IS_FALSE(tiers[0].ResetTime.empty());
            VERIFY_IS_TRUE(tiers[1].RemainingFraction == 1.0 && tiers[2].RemainingFraction == 0.0);
            VERIFY_IS_TRUE(ParseAgyUsage(R"({"status":"ERROR"})").empty());
        }

        TEST_METHOD(QuotaCachesPerAccountAndSkipsInactiveOrGatewayLogins)
        {
            TestDirectory directory;
            const auto path = directory.Path / L"accounts.dat";
            AgyPaths paths{ {}, {}, directory.Path / L"gateway.json" };
            auto login = std::make_shared<MemoryLogin>();
            int calls = 0;
            const auto query = [&] {
                ++calls;
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                return QuotaSnapshot{ now, { { L"gemini-5h", 0.75, L"tomorrow" } } };
            };
            {
                AccountManager manager{ path, login, paths, query };
                login->Value = MakeCredential("alice", "a", "ra");
                VERIFY_IS_TRUE(manager.RefreshQuota(L"alice") == QuotaStatus::Updated);
            }
            AccountManager reopened{ path, login, paths, query };
            VERIFY_IS_TRUE(reopened.RefreshQuota(L"alice") == QuotaStatus::Updated);
            login->Value = MakeCredential("bob", "b", "rb");
            VERIFY_IS_TRUE(reopened.RefreshQuota(L"alice") == QuotaStatus::SnapshotOnly);
            std::ofstream{ paths.GatewayConfig } << R"({"gateway":{"enabled":true}})";
            VERIFY_IS_TRUE(reopened.RefreshQuota(L"bob") == QuotaStatus::SnapshotOnly);
            VERIFY_ARE_EQUAL(1, calls);
            const auto list = reopened.List();
            const auto alice = std::ranges::find(list.Accounts, L"alice", &Account::Id);
            VERIFY_IS_TRUE(alice != list.Accounts.end() && alice->LastQuota && alice->LastQuota->Tiers[0].RemainingFraction == 0.75);
        }

        TEST_METHOD(QuotaDiscardsResultsWhenAnAccountIsSwitchedAwayAndBack)
        {
            ManagerFixture env;
            AccountManager querying{ env.Directory.Path / L"agy-accounts.json", env.Login, {}, [&] {
                SwitchTo(*env.Manager.BeginSwitch(), L"bob");
                SwitchTo(*env.Manager.BeginSwitch(), L"alice");
                return QuotaSnapshot{ 1, { { L"3p-5h", 0.25, {} } } };
            } };
            env.Login->Value = MakeCredential("bob", "b", "rb");
            env.Manager.List();
            env.Login->Value = MakeCredential("alice", "a", "ra");
            VERIFY_IS_TRUE(querying.RefreshQuota(L"alice") == QuotaStatus::SnapshotOnly);
            const auto list = querying.List();
            VERIFY_IS_TRUE(std::ranges::none_of(list.Accounts, [](const Account& a) { return a.LastQuota.has_value(); }));
        }

        TEST_METHOD(Agy15LoggedOutMetadataIsTreatedAsSignedOutWithoutStashing)
        {
            ManagerFixture env;
            const std::array<std::wstring, 3> metadataCases{
                LR"({"writer_id":"w1","auth_method":"consumer"})",
                LR"({"token":null,"writer_id":"w1"})",
                LR"({"token":{},"id_token_email":"alice@example.com"})"
            };
            for (const auto& metadata : metadataCases)
            {
                env.Login->Value = metadata;
                const auto list = env.Manager.List();
                VERIFY_IS_FALSE(list.Current.has_value());
                const auto flow = env.Manager.StartLogin();
                VERIFY_IS_FALSE(std::filesystem::exists(env.Directory.Path / L"agy-login-stash.json"));
                VERIFY_ARE_EQUAL(0, env.Login->Deletes);
                env.Manager.CancelLogin(flow);
                VERIFY_ARE_EQUAL(0, env.Login->Writes);
            }

            // A token with access_token but no refresh_token is still unrecognized and stashed.
            env.Login->Value = LR"({"token":{"access_token":"only-access"}})";
            const auto flow = env.Manager.StartLogin();
            VERIFY_IS_TRUE(std::filesystem::exists(env.Directory.Path / L"agy-login-stash.json"));
            VERIFY_ARE_EQUAL(1, env.Login->Deletes);
            env.Manager.CancelLogin(flow);
            VERIFY_ARE_EQUAL(1, env.Login->Writes);
        }

        TEST_METHOD(IdentifyPrefersExactSubAndMatchesEmailRecordsWithoutDuplicates)
        {
            ManagerFixture env;
            // Existing account stored by email:<address> (from agy 1.5 without id_token).
            env.Login->Value = MakeEmailCredential("alice@example.com", "a1", "r1");
            auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(1u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current == L"email:alice@example.com");

            // Re-signing in with full id_token (sub + email, new refresh token) matches the email: record without duplicating.
            const auto flow = env.Manager.StartLogin(L"email:alice@example.com");
            env.Login->Value = fmt::format(LR"({{"token":{{"access_token":"a2","refresh_token":"r2"}},"id_token":"{}"}})",
                                           MakeIdToken("alice-sub", "alice@example.com"));
            VERIFY_IS_TRUE(env.Manager.PollLogin(flow) == LoginStatus::Added);
            list = env.Manager.List();
            VERIFY_ARE_EQUAL(1u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current == L"email:alice@example.com");

            // Exact `sub` match takes priority over refresh_token / email fallback when `bob-sub` already exists.
            StoreData data;
            AccountRecord emailRec;
            emailRec.Id = L"email:bob@example.com";
            emailRec.Email = L"bob@example.com";
            emailRec.CredentialJson = MakeEmailCredential("bob@example.com", "b0", "rb-old");
            AccountRecord subRec;
            subRec.Id = L"bob-sub";
            subRec.Email = L"bob@example.com";
            subRec.CredentialJson = fmt::format(LR"({{"token":{{"refresh_token":"rb-sub"}},"id_token":"{}"}})",
                                                MakeIdToken("bob-sub", "bob@example.com"));
            data.Accounts.emplace(emailRec.Id, emailRec);
            data.Accounts.emplace(subRec.Id, subRec);
            const auto freshBob = ParseCredential(fmt::format(
                LR"({{"token":{{"refresh_token":"rb-old"}},"id_token":"{}","id_token_email":"bob@example.com"}})",
                MakeIdToken("bob-sub", "bob@example.com")));
            VERIFY_IS_TRUE(freshBob.has_value());
            const auto identified = Identify(data, *freshBob);
            VERIFY_IS_TRUE(identified.has_value() && identified->Subject == L"bob-sub");

            // Two distinct real `sub`s sharing an email stay distinct even if `id_token_email` is also present.
            StoreData legacy;
            AccountRecord firstRec;
            firstRec.Id = L"first";
            firstRec.Email = L"shared@example.com";
            firstRec.CredentialJson = fmt::format(LR"({{"token":{{"refresh_token":"r1"}},"id_token":"{}"}})",
                                                  MakeIdToken("first", "shared@example.com"));
            legacy.Accounts.emplace(firstRec.Id, firstRec);
            const auto secondCred = ParseCredential(fmt::format(
                LR"({{"token":{{"refresh_token":"r2"}},"id_token":"{}","id_token_email":"shared@example.com"}})",
                MakeIdToken("second", "shared@example.com")));
            VERIFY_IS_TRUE(secondCred.has_value());
            const auto secondId = Identify(legacy, *secondCred);
            VERIFY_IS_TRUE(secondId.has_value() && secondId->Subject == L"second");
        }

        TEST_METHOD(OversizedIdTokenReplacesEmptyOrNullIdTokenEmail)
        {
            for (const auto* extra : { LR"("id_token_email":"")", LR"("id_token_email":null)" })
            {
                const auto json = fmt::format(LR"({{"token":{{"refresh_token":"r"}},"id_token":"{}",{}}})",
                                              MakeIdToken("alice", "alice@example.com", 3000), extra);
                const auto encoded = EncodeLoginForWindows(json);
                const auto parsed = ParseCredential(encoded.Json);
                VERIFY_IS_TRUE(parsed.has_value());
                VERIFY_IS_TRUE(parsed->TokenEmail == L"alice@example.com");
            }
        }

        TEST_METHOD(CorruptStoreIsSetAsideWithoutOverwriting)
        {
            ManagerFixture env;
            const auto path = env.Directory.Path / L"agy-accounts.json";
            const std::string corrupt = "not-a-valid-store-payload";
            {
                std::ofstream out{ path, std::ios::binary };
                out << corrupt;
            }
            env.Login->Value = MakeCredential("carol", "c1", "rc");
            const auto list = env.Manager.List();
            VERIFY_ARE_EQUAL(1u, list.Accounts.size());
            VERIFY_IS_TRUE(list.Current == L"carol");

            bool foundBackup = false;
            for (const auto& entry : std::filesystem::directory_iterator{ env.Directory.Path })
            {
                const auto name = entry.path().filename().wstring();
                if (name.starts_with(L"agy-accounts.json.corrupt-"))
                {
                    std::ifstream in{ entry.path(), std::ios::binary };
                    const std::string saved{ std::istreambuf_iterator<char>{ in }, std::istreambuf_iterator<char>{} };
                    if (saved == corrupt)
                    {
                        foundBackup = true;
                    }
                }
            }
            VERIFY_IS_TRUE(foundBackup);
        }

        TEST_METHOD(PollLoginDesktopSyncFailureRetriesCleanlyWithoutRewritingLogin)
        {
            TestDirectory directory;
            auto login = std::make_shared<MemoryLogin>();
            AgyPaths paths{ directory.Path / L"standalone", directory.Path / L"scope", {} };
            const auto path = directory.Path / L"accounts.dat";
            AccountManager manager{ path, login, paths };
            login->Value = MakeCredential("alice", "a1", "ra");
            manager.List();

            const auto flow = manager.StartLogin();
            login->Value = MakeCredential("bob", "b1", "rb");
            // Create a directory where DesktopScope file lives so DeleteFileW fails.
            std::filesystem::create_directories(paths.DesktopScope);
            VERIFY_THROWS(manager.PollLogin(flow), wil::ResultException);
            const auto mid = manager.List();
            VERIFY_IS_TRUE(mid.SwitchIncomplete);
            VERIFY_IS_TRUE(HasAccount(mid, L"bob"));

            // Fix file access and retry PollLogin: completes without rewriting CredMan.
            std::filesystem::remove_all(paths.DesktopScope);
            std::ofstream{ paths.DesktopScope } << "cached";
            const auto writesBefore = login->Writes;
            VERIFY_IS_TRUE(manager.PollLogin(flow) == LoginStatus::Added);
            VERIFY_ARE_EQUAL(writesBefore, login->Writes);
            VERIFY_IS_FALSE(std::filesystem::exists(paths.DesktopScope));
            VERIFY_IS_FALSE(manager.List().SwitchIncomplete);
            VERIFY_IS_TRUE(manager.PollLogin(flow) == LoginStatus::Ended);
        }

        TEST_METHOD(FailedSwitchWriteKeepsPendingLoginAndRollsBackIncompleteTarget)
        {
            ManagerFixture env;
            env.Login->Value = MakeCredential("alice", "a1", "ra");
            env.Manager.List();
            env.Login->Value = MakeCredential("bob", "b1", "rb");
            env.Manager.List();
            env.Login->Value = MakeCredential("alice", "a1", "ra");
            env.Manager.List();

            // Write failure during normal switch does not mark unchanged alice as SwitchIncomplete.
            env.Login->FailWrites = true;
            VERIFY_THROWS(SwitchTo(*env.Manager.BeginSwitch(), L"bob"), std::runtime_error);
            const auto afterFail = env.Manager.List();
            VERIFY_IS_TRUE(afterFail.Current == L"alice");
            VERIFY_IS_FALSE(afterFail.SwitchIncomplete);

            // Write failure while a login is pending leaves the pending login restorable on cancel.
            env.Login->FailWrites = false;
            const auto flow = env.Manager.StartLogin();
            VERIFY_IS_FALSE(env.Login->Value.has_value());
            env.Login->FailWrites = true;
            VERIFY_THROWS(SwitchTo(*env.Manager.BeginSwitch(), L"bob"), std::runtime_error);
            env.Login->FailWrites = false;
            env.Manager.CancelLogin(flow);
            VERIFY_IS_TRUE(env.Login->Value.has_value());
            VERIFY_IS_TRUE(ParseCredential(*env.Login->Value)->RefreshToken == L"ra");

            // Successful switch while a login is pending ends the pending flow without restoring alice.
            const auto secondFlow = env.Manager.StartLogin();
            VERIFY_IS_TRUE(SwitchTo(*env.Manager.BeginSwitch(), L"bob") == SwitchResult::Switched);
            VERIFY_IS_TRUE(env.Manager.PollLogin(secondFlow) == LoginStatus::Ended);
            VERIFY_IS_TRUE(ParseCredential(*env.Login->Value)->RefreshToken == L"rb");
        }

        TEST_METHOD(ParseAgyUsageHandlesNullAndMismatchedJsonFields)
        {
            const auto withNullReset = R"({"status":"SUCCESS","command":{"data":{"groups":[
                null,
                {"buckets":null},
                {"buckets":[
                    null,
                    {"id":null,"remaining_fraction":0.5,"reset_time":null},
                    {"id":"gemini-5h","remaining_fraction":1.0,"reset_time":null},
                    {"id":"3p-weekly","remaining_fraction":null,"reset_time":"2026-12-01T00:00:00Z"}
                ]}
            ]}}})";
            const auto tiers = ParseAgyUsage(withNullReset);
            VERIFY_ARE_EQUAL(1u, tiers.size());
            VERIFY_IS_TRUE(tiers[0].Id == L"gemini-5h");
            VERIFY_ARE_EQUAL(1.0, tiers[0].RemainingFraction);
            VERIFY_IS_TRUE(tiers[0].ResetTime.empty());

            VERIFY_IS_TRUE(ParseAgyUsage(R"({"status":null,"command":null})").empty());
            VERIFY_IS_TRUE(ParseAgyUsage(R"({"status":"SUCCESS","command":null})").empty());
            VERIFY_IS_TRUE(ParseAgyUsage(R"({"status":"SUCCESS","command":{"data":null}})").empty());
            VERIFY_IS_TRUE(ParseAgyUsage(R"({"status":"SUCCESS","command":{"data":{"groups":null}}})").empty());
        }

        TEST_METHOD(GatewayConfigNullDoesNotThrowAndQuotaFailureResetsAfterReauth)
        {
            TestDirectory directory;
            const auto path = directory.Path / L"accounts.dat";
            AgyPaths paths{ {}, {}, directory.Path / L"gateway.json" };
            auto login = std::make_shared<MemoryLogin>();
            int calls = 0;
            bool shouldFail = true;
            const auto query = [&]() -> QuotaSnapshot {
                ++calls;
                if (shouldFail)
                {
                    throw std::runtime_error("transient quota error");
                }
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                return QuotaSnapshot{ now, { { L"gemini-5h", 0.5, {} } } };
            };
            AccountManager manager{ path, login, paths, query };
            login->Value = MakeCredential("alice", "a1", "ra");
            manager.List();

            // Null/malformed gateway config fields must not throw out of RefreshQuota.
            std::ofstream{ paths.GatewayConfig } << R"({"gateway":null})";
            VERIFY_IS_TRUE(manager.RefreshQuota(L"alice") == QuotaStatus::Failed);
            VERIFY_ARE_EQUAL(1, calls);

            // Within 20s without login change, failure cooldown avoids hammering agy.
            std::ofstream{ paths.GatewayConfig } << R"({"gateway":{"enabled":null}})";
            VERIFY_IS_TRUE(manager.RefreshQuota(L"alice") == QuotaStatus::Failed);
            VERIFY_ARE_EQUAL(1, calls);

            // Re-authenticating advances LoginGeneration so retrying quota immediately queries again.
            shouldFail = false;
            const auto flow = manager.StartLogin(L"alice");
            login->Value = MakeCredential("alice", "a2", "ra");
            VERIFY_IS_TRUE(manager.PollLogin(flow) == LoginStatus::Added);
            VERIFY_IS_TRUE(manager.RefreshQuota(L"alice") == QuotaStatus::Updated);
            VERIFY_ARE_EQUAL(2, calls);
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
            store->Clear();
            store->Clear();
            VERIFY_IS_FALSE(store->Read().has_value());
        }

        TEST_METHOD(CompactLabelsInitialsAndResetCountdownsFormatCleanly)
        {
            VERIFY_IS_TRUE(FormatCompactAccountLabel(L"  alice.smith@gmail.com  ") == L"alice.smith");
            VERIFY_IS_TRUE(FormatCompactAccountLabel(L"verylongusername12345@example.com", 10) == L"verylongu\u2026");
            VERIFY_IS_TRUE(FormatCompactAccountLabel(L"Bob", 10) == L"Bob");
            VERIFY_IS_TRUE(FormatCompactAccountLabel(L"   ").empty());

            VERIFY_IS_TRUE(AccountInitial(L"alice@example.com", L"charlie") == L"C");
            VERIFY_IS_TRUE(AccountInitial(L"alice@example.com") == L"A");
            VERIFY_IS_TRUE(AccountInitial(L"---") == L"?");

            const auto baseMs = ParseIso8601UtcMilliseconds(L"2026-12-03T12:00:00Z");
            VERIFY_IS_TRUE(baseMs.has_value());
            const auto sameWithOffset = ParseIso8601UtcMilliseconds(L"2026-12-03T20:00:00+08:00");
            VERIFY_IS_TRUE(sameWithOffset.has_value());
            VERIFY_ARE_EQUAL(*baseMs, *sameWithOffset);
            const auto withFraction = ParseIso8601UtcMilliseconds(L"2026-12-03T12:00:30.500Z");
            VERIFY_IS_TRUE(withFraction.has_value());
            VERIFY_ARE_EQUAL(*baseMs + 30500, *withFraction);

            VERIFY_IS_TRUE(FormatQuotaResetCountdown(L"2026-12-03T12:00:45Z", *baseMs) == std::optional<std::wstring>{ L"<1m" });
            VERIFY_IS_TRUE(FormatQuotaResetCountdown(L"2026-12-03T12:45:00Z", *baseMs) == std::optional<std::wstring>{ L"45m" });
            VERIFY_IS_TRUE(FormatQuotaResetCountdown(L"2026-12-03T14:15:00Z", *baseMs) == std::optional<std::wstring>{ L"2h 15m" });
            VERIFY_IS_TRUE(FormatQuotaResetCountdown(L"2026-12-06T16:00:00Z", *baseMs) == std::optional<std::wstring>{ L"3d 4h" });
            VERIFY_IS_FALSE(FormatQuotaResetCountdown(L"2026-12-03T11:59:59Z", *baseMs).has_value());
            VERIFY_IS_FALSE(FormatQuotaResetCountdown(L"not-a-timestamp", *baseMs).has_value());
        }

        TEST_METHOD(RecommendSwitchTargetSelectsHealthiestAlternateOnlyWhenNeeded)
        {
            const auto makeQuota = [](double fiveHour, double weekly) {
                return QuotaSnapshot{ 1000, { { L"gemini-5h", fiveHour, {} }, { L"gemini-weekly", weekly, {} } } };
            };

            // Healthy current account -> no recommendation.
            AccountList healthy{
                { { L"A", L"alice@example.com", false, makeQuota(0.65, 0.80) },
                  { L"B", L"bob@example.com", false, makeQuota(0.95, 0.95) } },
                L"A"
            };
            VERIFY_IS_FALSE(FindRecommendedSwitchTarget(healthy).has_value());

            // Low current account -> pick healthiest available alternate, skipping NeedsSignIn.
            AccountList low{
                { { L"A", L"alice@example.com", false, makeQuota(0.10, 0.70) },
                  { L"B", L"bob@example.com", true, makeQuota(0.99, 0.99) },
                  { L"C", L"carol@example.com", false, makeQuota(0.60, 0.70) },
                  { L"D", L"dave@example.com", false, makeQuota(0.85, 0.90) } },
                L"A"
            };
            VERIFY_IS_TRUE(FindRecommendedSwitchTarget(low) == std::optional<std::wstring>{ L"D" });

            // Marginal difference (< 15% above current) does not nag.
            AccountList marginal{
                { { L"A", L"alice@example.com", false, makeQuota(0.18, 0.80) },
                  { L"B", L"bob@example.com", false, makeQuota(0.28, 0.80) } },
                L"A"
            };
            VERIFY_IS_FALSE(FindRecommendedSwitchTarget(marginal).has_value());

            // Current needs reauth -> recommend best healthy alternate.
            AccountList reauth{
                { { L"A", L"alice@example.com", true, std::nullopt },
                  { L"B", L"bob@example.com", false, makeQuota(0.75, 0.80) } },
                L"A"
            };
            VERIFY_IS_TRUE(FindRecommendedSwitchTarget(reauth) == std::optional<std::wstring>{ L"B" });
        }

        TEST_METHOD(AccountManagerNotifiesSubscribersWithoutDeadlockAndPopulatesSecondaryLabel)
        {
            TestDirectory directory;
            auto login = std::make_shared<MemoryLogin>();
            const auto query = []() -> QuotaSnapshot {
                const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                return QuotaSnapshot{ now, { { L"gemini-5h", 0.8, {} } } };
            };
            AccountManager manager{ directory.Path / L"agy-accounts.json", login, {}, query };
            login->Value = MakeCredential("alice", "a1", "ra");
            const auto initial = manager.List();
            VERIFY_ARE_EQUAL(size_t{ 1 }, initial.Accounts.size());
            VERIFY_IS_TRUE(initial.Accounts[0].Label == L"alice@example.com");
            VERIFY_IS_TRUE(initial.Accounts[0].SecondaryLabel == L"alice");

            int notifications = 0;
            size_t observedCount = 0;
            auto subscription = manager.Subscribe([&]() {
                ++notifications;
                // Re-entering List() inside the callback must not deadlock.
                observedCount = manager.List().Accounts.size();
            });
            VERIFY_IS_TRUE(static_cast<bool>(subscription.Token));

            const auto flow = manager.StartLogin();
            VERIFY_ARE_EQUAL(1, notifications);
            login->Value = MakeCredential("bob", "b1", "rb");
            VERIFY_IS_TRUE(manager.PollLogin(flow) == LoginStatus::Added);
            VERIFY_ARE_EQUAL(2, notifications);
            VERIFY_ARE_EQUAL(size_t{ 2 }, observedCount);

            {
                auto tx = manager.BeginSwitch();
                VERIFY_IS_TRUE(SwitchTo(*tx, L"alice") == SwitchResult::Switched);
            }
            VERIFY_ARE_EQUAL(3, notifications);

            VERIFY_IS_TRUE(manager.RefreshQuota(L"alice") == QuotaStatus::Updated);
            VERIFY_ARE_EQUAL(4, notifications);

            manager.RemoveAccount(L"bob");
            VERIFY_ARE_EQUAL(5, notifications);
            VERIFY_ARE_EQUAL(size_t{ 1 }, observedCount);

            // Dropping subscription stops further notifications.
            subscription = {};
            const auto cancelFlow = manager.StartLogin();
            manager.CancelLogin(cancelFlow);
            VERIFY_ARE_EQUAL(5, notifications);
        }

        TEST_METHOD(WorkspaceProxyConfigSanitizesUrlsParsesWinInetAndResolvesScopes)
        {
            namespace Proxy = winrt::TerminalApp::implementation::WorkspaceProxyConfig;
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;
            using winrt::Microsoft::Terminal::Settings::Model::ProxyMode;
            using winrt::Microsoft::Terminal::Settings::Model::ProxyScope;

            // URL sanitization
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"  http://127.0.0.1:7897  ") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"HTTPS://proxy.corp.local:8080/") == L"https://proxy.corp.local:8080");
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"socks5://[::1]:7897") == L"socks5://[::1]:7897");
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"socks5h://localhost:1080") == L"socks5h://localhost:1080");
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"socks4://127.0.0.1:1080") == L"socks4://127.0.0.1:1080");
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"http://user:pass@127.0.0.1:7897").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"ftp://127.0.0.1:7897").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"http://127.0.0.1:7897;calc").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"http://127.0.0.1:99999").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"http://127.0.0.1:7897/path").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"http://").empty());
            VERIFY_IS_TRUE(Proxy::SanitizeProxyUrl(L"").empty());

            // WinINET ProxyServer normalization
            VERIFY_IS_TRUE(Proxy::NormalizeWinInetProxyServer(L"127.0.0.1:7897") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(Proxy::NormalizeWinInetProxyServer(L"http=127.0.0.1:7890;https=127.0.0.1:7897") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(Proxy::NormalizeWinInetProxyServer(L"socks=127.0.0.1:7898") == L"socks5://127.0.0.1:7898");

            // NO_PROXY normalization & loopback guarantee
            VERIFY_IS_TRUE(Proxy::NormalizeNoProxyList(L"", false) == L"localhost,127.0.0.1,::1");
            VERIFY_IS_TRUE(Proxy::NormalizeNoProxyList(L".corp.local,bad$host,LOCALHOST", false) == L".corp.local,LOCALHOST,127.0.0.1,::1");
            VERIFY_IS_TRUE(Proxy::NormalizeNoProxyList(L"<local>;*.internal.corp;bad$host", true) == L"localhost,*.internal.corp,127.0.0.1,::1");

            // Scope + per-agent resolution
            Proxy::ProxySettingsSnapshot cfg;
            cfg.Mode = ProxyMode::Manual;
            cfg.Scope = ProxyScope::Agents;
            cfg.Url = L"http://127.0.0.1:7897";
            cfg.NoProxy = L".corp.local";

            VERIFY_IS_FALSE(Proxy::ResolveForAllTerminals(cfg).HasProxy());
            const auto agyDefault = Proxy::ResolveForAgent(cfg, Resume::AgyProvider);
            VERIFY_IS_TRUE(agyDefault.HasProxy());
            VERIFY_IS_TRUE(agyDefault.ProxyUrl == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(agyDefault.NoProxy == L".corp.local,localhost,127.0.0.1,::1");
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::CodexProvider).HasProxy());
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::ClaudeProvider).HasProxy());
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::DshProvider).HasProxy());

            // Explicit allowlist excludes claude and dsh (e.g. direct DeepSeek API)
            cfg.Agents = std::vector<std::wstring>{ L"agy", L"codex" };
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::AgyProvider).HasProxy());
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::CodexProvider).HasProxy());
            VERIFY_IS_FALSE(Proxy::ResolveForAgent(cfg, Resume::ClaudeProvider).HasProxy());
            VERIFY_IS_FALSE(Proxy::ResolveForAgent(cfg, Resume::DshProvider).HasProxy());

            cfg.Agents = std::vector<std::wstring>{ L"dsh" };
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::DshProvider).HasProxy());
            VERIFY_IS_FALSE(Proxy::ResolveForAgent(cfg, Resume::AgyProvider).HasProxy());

            // Explicit empty allowlist disables all agents
            cfg.Agents = std::vector<std::wstring>{};
            VERIFY_IS_FALSE(Proxy::ResolveForAgent(cfg, Resume::AgyProvider).HasProxy());

            // Scope::All applies to both regular terminals and agents
            cfg.Scope = ProxyScope::All;
            VERIFY_IS_TRUE(Proxy::ResolveForAllTerminals(cfg).HasProxy());
            VERIFY_IS_TRUE(Proxy::ResolveForAgent(cfg, Resume::ClaudeProvider).HasProxy());

            // System mode respects Enabled flag and merges ProxyOverride
            Proxy::ProxySettingsSnapshot sysCfg;
            sysCfg.Mode = ProxyMode::System;
            sysCfg.Scope = ProxyScope::Agents;
            sysCfg.NoProxy = L"localhost,127.0.0.1,::1";

            Proxy::SystemProxySnapshot disabledSys;
            disabledSys.Enabled = false;
            disabledSys.RawProxyServer = L"127.0.0.1:7897";
            disabledSys.NormalizedUrl = L"http://127.0.0.1:7897";
            VERIFY_IS_FALSE(Proxy::ResolveForAgent(sysCfg, Resume::AgyProvider, disabledSys).HasProxy());

            Proxy::SystemProxySnapshot enabledSys = disabledSys;
            enabledSys.Enabled = true;
            enabledSys.NormalizedNoProxy = L"localhost,*.lan,127.0.0.1,::1";
            const auto sysResolved = Proxy::ResolveForAgent(sysCfg, Resume::AgyProvider, enabledSys);
            VERIFY_IS_TRUE(sysResolved.HasProxy());
            VERIFY_IS_TRUE(sysResolved.ProxyUrl == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(sysResolved.NoProxy == L"localhost,127.0.0.1,::1,*.lan");

            // MergeAgentEnvironment: Dubhe proxy overrides hook proxy while keeping config dirs
            const std::map<std::wstring, std::wstring> hookEnv{
                { L"http_proxy", L"http://127.0.0.1:7890" },
                { L"HTTPS_PROXY", L"http://127.0.0.1:7890" },
                { L"GEMINI_CLI_HOME", L"C:\\Users\\dev\\.agy-alt" },
            };
            const auto mergedOverride = Proxy::MergeAgentEnvironment(agyDefault, hookEnv);
            VERIFY_IS_TRUE(mergedOverride.find(L"http_proxy") == mergedOverride.end());
            VERIFY_IS_TRUE(mergedOverride.at(L"HTTP_PROXY") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(mergedOverride.at(L"HTTPS_PROXY") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(mergedOverride.at(L"ALL_PROXY") == L"http://127.0.0.1:7897");
            VERIFY_IS_TRUE(mergedOverride.at(L"NO_PROXY") == L".corp.local,localhost,127.0.0.1,::1");
            VERIFY_IS_TRUE(mergedOverride.at(L"GEMINI_CLI_HOME") == L"C:\\Users\\dev\\.agy-alt");

            const auto mergedOff = Proxy::MergeAgentEnvironment({}, hookEnv);
            VERIFY_IS_TRUE(mergedOff.at(L"http_proxy") == L"http://127.0.0.1:7890");
            VERIFY_IS_TRUE(mergedOff.at(L"GEMINI_CLI_HOME") == L"C:\\Users\\dev\\.agy-alt");

            // Process environment block builder unsets conflicting keys and injects proxy keys
            const auto envBlock = Proxy::BuildProcessEnvironmentBlock(
                { L"GEMINI_API_KEY", L"GOOGLE_GEMINI_BASE_URL" },
                Proxy::ToEnvironmentMap(agyDefault));
            VERIFY_IS_TRUE(envBlock.size() >= 2);
            VERIFY_ARE_EQUAL(L'\0', envBlock[envBlock.size() - 1]);
            VERIFY_ARE_EQUAL(L'\0', envBlock[envBlock.size() - 2]);
            bool foundHttpProxy = false;
            bool foundGeminiApiKey = false;
            for (const wchar_t* cursor = envBlock.data(); *cursor != L'\0';)
            {
                const std::wstring_view entry{ cursor };
                cursor += entry.size() + 1;
                if (entry == L"HTTP_PROXY=http://127.0.0.1:7897")
                {
                    foundHttpProxy = true;
                }
                if (entry.starts_with(L"GEMINI_API_KEY="))
                {
                    foundGeminiApiKey = true;
                }
            }
            VERIFY_IS_TRUE(foundHttpProxy);
            VERIFY_IS_FALSE(foundGeminiApiKey);

            // Loopback reachability probe
            VERIFY_IS_TRUE(Proxy::IsLoopbackProxyUrl(L"http://127.0.0.1:7897"));
            VERIFY_IS_TRUE(Proxy::IsLoopbackProxyUrl(L"socks5://[::1]:7897"));
            VERIFY_IS_FALSE(Proxy::IsLoopbackProxyUrl(L"http://proxy.example.com:8080"));
            VERIFY_IS_TRUE(Proxy::IsLoopbackProxyReachable(L"http://proxy.example.com:8080"));

            WSADATA wsaData{};
            if (WSAStartup(MAKEWORD(2, 2), &wsaData) == 0)
            {
                const auto cleanupWsa = wil::scope_exit([]() noexcept { WSACleanup(); });
                SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (listener != INVALID_SOCKET)
                {
                    sockaddr_in addr{};
                    addr.sin_family = AF_INET;
                    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    addr.sin_port = 0;
                    if (bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 &&
                        listen(listener, 1) == 0)
                    {
                        int addrLen = sizeof(addr);
                        if (getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrLen) == 0)
                        {
                            const auto port = ntohs(addr.sin_port);
                            const auto url = fmt::format(L"http://127.0.0.1:{}", port);
                            VERIFY_IS_TRUE(Proxy::IsLoopbackProxyReachable(url, std::chrono::milliseconds{ 150 }));
                            closesocket(listener);
                            listener = INVALID_SOCKET;
                            VERIFY_IS_FALSE(Proxy::IsLoopbackProxyReachable(url, std::chrono::milliseconds{ 150 }));
                        }
                    }
                    if (listener != INVALID_SOCKET)
                    {
                        closesocket(listener);
                    }
                }
            }
        }

        TEST_METHOD(InteractiveCodexResumeAndAgyLoginInjectSanitizedProxy)
        {
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;
            winrt::Microsoft::Terminal::Settings::Model::AgentResumeInfo codexInfo{};
            codexInfo.Version = Resume::CurrentVersion;
            codexInfo.WorkspaceId = winrt::guid{ 0x11111111, 0x2222, 0x3333, { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb } };
            codexInfo.Provider = Resume::CodexProvider;
            codexInfo.SessionId = L"0199f847-29b2-7d53-9901-8ccde9f11234";
            codexInfo.RequiresConfirmation = true;
            codexInfo.AutoResume = false;

            const Resume::CapturedEnvironment proxyEnv{
                { L"HTTP_PROXY", L"http://127.0.0.1:7897" },
                { L"HTTPS_PROXY", L"http://127.0.0.1:7897" },
                { L"ALL_PROXY", L"http://127.0.0.1:7897" },
                { L"NO_PROXY", L"localhost,127.0.0.1,::1" },
            };

            // Default PowerShell profile uses Get-Command codex (invoking user's $PROFILE wrapper) + scoped proxy env
            const auto pwshCmd = std::wstring{ Resume::BuildInteractiveCodexResumeCommandline(
                codexInfo,
                L"pwsh.exe -NoLogo",
                L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd",
                proxyEnv) };
            VERIFY_IS_TRUE(pwshCmd.find(L"Get-Command codex") != std::wstring::npos);
            VERIFY_IS_TRUE(pwshCmd.find(L"http://127.0.0.1:7897") != std::wstring::npos);
            VERIFY_IS_TRUE(pwshCmd.find(L"codex resume 0199f847-29b2-7d53-9901-8ccde9f11234") != std::wstring::npos);

            // Unsupported default shell falls back to cmd.exe with scoped proxy env
            const auto fallbackCmd = std::wstring{ Resume::BuildInteractiveCodexResumeCommandline(
                codexInfo,
                L"wsl.exe -d Ubuntu",
                L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd",
                proxyEnv) };
            VERIFY_IS_TRUE(fallbackCmd.find(LR"(if not defined HTTP_PROXY set "HTTP_PROXY=http://127.0.0.1:7897")") != std::wstring::npos);
            VERIFY_IS_TRUE(fallbackCmd.find(LR"("C:\Users\dev\AppData\Roaming\npm\codex.cmd" resume 0199f847-29b2-7d53-9901-8ccde9f11234)") != std::wstring::npos);

            // Unsupported shell with no proxy falls back to exact BuildCodexCommandline
            const auto fallbackPlain = Resume::BuildInteractiveCodexResumeCommandline(
                codexInfo,
                L"wsl.exe -d Ubuntu",
                L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd");
            VERIFY_IS_TRUE(fallbackPlain == Resume::BuildCodexCommandline(
                codexInfo.SessionId,
                L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd"));

            // AGY login commandline (runs when local agy CLI is installed)
            const auto baseLogin = AgyLoginCommandline();
            if (!baseLogin.empty())
            {
                const std::map<std::wstring, std::wstring> mixedEnv{
                    { L"HTTP_PROXY", L"http://127.0.0.1:7897" },
                    { L"HTTPS_PROXY", L"http://127.0.0.1:7897;calc" },
                    { L"NO_PROXY", L"localhost,127.0.0.1,::1" },
                    { L"GEMINI_CLI_HOME", L"C:\\Users\\dev\\.agy-alt" },
                };
                const auto proxiedLogin = AgyLoginCommandline(mixedEnv);
                VERIFY_IS_TRUE(proxiedLogin.find(LR"(set "GEMINI_API_KEY=" & set "GOOGLE_GEMINI_BASE_URL=")") != std::wstring::npos);
                VERIFY_IS_TRUE(proxiedLogin.find(LR"(set "HTTP_PROXY=http://127.0.0.1:7897")") != std::wstring::npos);
                VERIFY_IS_TRUE(proxiedLogin.find(LR"(set "NO_PROXY=localhost,127.0.0.1,::1")") != std::wstring::npos);
                VERIFY_IS_TRUE(proxiedLogin.find(L"calc") == std::wstring::npos);
                VERIFY_IS_TRUE(proxiedLogin.find(L"GEMINI_CLI_HOME") == std::wstring::npos);
            }
        }

        TEST_METHOD(WorkspaceLiveQuotaParsesCodexRpcAndClaudeUsage)
        {
            namespace LiveQuota = winrt::TerminalApp::implementation::WorkspaceLiveQuota;
            const int64_t nowMs = 1'775'000'000'000ll;

            // 1. Codex app-server JSON-RPC parser: prefers "codex" limit entry, normalizes 5h/7d windows, formats plan label
            const std::string accountResp = R"({
                "id": 2,
                "result": {
                    "account": {
                        "email": "dev@example.com",
                        "planType": "pro"
                    }
                }
            })";
            const std::string limitsResp = R"({
                "id": 3,
                "result": {
                    "rateLimitsByLimitId": {
                        "spark": {
                            "primary": { "usedPercent": 99, "windowDurationMins": 300, "resetsAt": 1775010000 }
                        },
                        "codex": {
                            "planType": "pro",
                            "primary": { "usedPercent": 64, "windowDurationMins": 10080, "resetsAt": 1775500000 },
                            "secondary": { "usedPercent": 28, "windowDurationMins": 300, "resetsAt": 1775010000 }
                        }
                    }
                }
            })";
            const auto codexQuota = LiveQuota::ParseCodexAppServerResponses(accountResp, limitsResp, nowMs);
            VERIFY_IS_TRUE(codexQuota.has_value());
            VERIFY_IS_TRUE(codexQuota->Valid);
            VERIFY_ARE_EQUAL(std::wstring{ L"Pro" }, codexQuota->PlanLabel);
            VERIFY_ARE_EQUAL(std::wstring{ L"dev@example.com" }, codexQuota->AccountLabel);
            // Normalized so PrimaryLimit = 5h (<=600 min) and SecondaryLimit = 7d (>600 min)
            VERIFY_IS_TRUE(codexQuota->PrimaryLimit.Valid);
            VERIFY_ARE_EQUAL(28.0, codexQuota->PrimaryLimit.UsedPercent);
            VERIFY_ARE_EQUAL(300u, codexQuota->PrimaryLimit.WindowMinutes);
            VERIFY_ARE_EQUAL(1'775'010'000'000ll, codexQuota->PrimaryLimit.ResetsAtMs);
            VERIFY_IS_TRUE(codexQuota->SecondaryLimit.Valid);
            VERIFY_ARE_EQUAL(64.0, codexQuota->SecondaryLimit.UsedPercent);
            VERIFY_ARE_EQUAL(10080u, codexQuota->SecondaryLimit.WindowMinutes);
            VERIFY_ARE_EQUAL(1'775'500'000'000ll, codexQuota->SecondaryLimit.ResetsAtMs);

            // JSON-RPC error returns nullopt
            const auto errQuota = LiveQuota::ParseCodexAppServerResponses(
                accountResp,
                R"({"id":3,"error":{"code":-32000,"message":"unauthenticated"}})",
                nowMs);
            VERIFY_IS_FALSE(errQuota.has_value());

            // 2. Claude `/usage` output parser: JSON envelope unwrap + ANSI strip + `% used` & `% left` + ignores Sonnet-only / Extra usage / Estimated cost
            const std::string claudeJsonOut =
                R"({"result":"\u001b[1mCurrent session\u001b[0m\n  24% used\n\nCurrent week (all models)\n  35% left\n\nCurrent week (Sonnet only)\n  90% used\n\nExtra usage\n  50% used\n\nEstimated cost: $12.34\nCurrent session\n  99% used\n"})";
            const auto claudeQuota = LiveQuota::ParseClaudeUsageOutput(claudeJsonOut, nowMs);
            VERIFY_IS_TRUE(claudeQuota.has_value());
            VERIFY_IS_TRUE(claudeQuota->Valid);
            VERIFY_IS_TRUE(claudeQuota->PrimaryLimit.Valid);
            VERIFY_ARE_EQUAL(24.0, claudeQuota->PrimaryLimit.UsedPercent);
            VERIFY_ARE_EQUAL(300u, claudeQuota->PrimaryLimit.WindowMinutes);
            VERIFY_IS_TRUE(claudeQuota->SecondaryLimit.Valid);
            VERIFY_ARE_EQUAL(65.0, claudeQuota->SecondaryLimit.UsedPercent);
            VERIFY_ARE_EQUAL(10080u, claudeQuota->SecondaryLimit.WindowMinutes);

            // 3. Third-party endpoint safety guard: MUST NOT query official Claude `/usage`
            const auto thirdPartySkipped = LiveQuota::RefreshClaudeLiveQuota(true, true);
            VERIFY_IS_FALSE(thirdPartySkipped.has_value());
        }

        TEST_METHOD(DeepSeekHarnessZeroInvasionResumeMountAndStatusStateMachine)
        {
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;

            const auto tempRoot = std::filesystem::temp_directory_path() /
                                  (L"dubhe_dsh_resume_test_" + std::to_wstring(GetCurrentProcessId()));
            const auto cleanup = wil::scope_exit([&]() noexcept {
                std::error_code ec;
                std::filesystem::remove_all(tempRoot, ec);
            });
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);

            const auto dshTuiDir = tempRoot / L".dsh-tui";
            const auto dshHomeDir = tempRoot / L".dsh";
            const auto projDir = dshHomeDir / L"storages" / L"session_projcache" / L"sessions";
            std::filesystem::create_directories(dshTuiDir);
            std::filesystem::create_directories(projDir);

            // 1. Provider validation, env sanitization, and resume commandline generation
            const std::wstring sid1 = L"2b0eb3a5-ebc3-4326-8585-5176a3d9e790";
            const std::wstring sid2 = L"6dc5fc86-4f4c-4e3a-97b5-c09e1310d653";
            VERIFY_IS_TRUE(Resume::IsSupportedAutoResumeProvider(Resume::DshProvider));
            VERIFY_IS_TRUE(Resume::IsValidSessionId(Resume::DshProvider, sid1));
            VERIFY_IS_FALSE(Resume::IsValidSessionId(Resume::DshProvider, L"not-a-uuid"));

            const Resume::CapturedEnvironment rawEnv{
                { L"DSH_HOME", L"C:\\Users\\dev\\.dsh-custom" },
                { L"DEEPSEEK_BASE_URL", L"https://api.deepseek.com" },
                { L"DSH_PERMISSION_MODE", L"danger-full-access" },
                { L"DSH_TUI_CLAUDE_PERMISSION_MODE", L"bypasspermissions" },
                { L"DEEPSEEK_API_KEY", L"sk-secret-must-never-be-captured" },
                { L"HTTP_PROXY", L"http://127.0.0.1:7897" },
            };
            const auto safeEnv = Resume::SanitizeCapturedEnvironment(Resume::DshProvider, rawEnv);
            VERIFY_ARE_EQUAL(5u, safeEnv.size());
            VERIFY_IS_TRUE(safeEnv.contains(L"DSH_HOME"));
            VERIFY_IS_TRUE(safeEnv.contains(L"DEEPSEEK_BASE_URL"));
            VERIFY_ARE_EQUAL(std::wstring{ L"danger-full-access" }, safeEnv.at(L"DSH_PERMISSION_MODE"));
            VERIFY_ARE_EQUAL(std::wstring{ L"bypassPermissions" }, safeEnv.at(L"DSH_TUI_CLAUDE_PERMISSION_MODE"));
            VERIFY_IS_TRUE(safeEnv.contains(L"HTTP_PROXY"));
            VERIFY_IS_FALSE(safeEnv.contains(L"DEEPSEEK_API_KEY"));

            const Resume::CapturedEnvironment invalidDshPermEnv{
                { L"DSH_PERMISSION_MODE", L"unrestricted;calc" },
                { L"DSH_TUI_CLAUDE_PERMISSION_MODE", L"unknownMode" },
            };
            VERIFY_IS_TRUE(Resume::SanitizeCapturedEnvironment(Resume::DshProvider, invalidDshPermEnv).empty());

            winrt::Microsoft::Terminal::Settings::Model::AgentResumeInfo info{};
            info.Version = Resume::CurrentVersion;
            info.WorkspaceId = winrt::guid{ 0x11111111, 0x2222, 0x3333, { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb } };
            info.PaneSessionId = winrt::guid{ 0xaaaaaaaa, 0xbbbb, 0xcccc, { 0xdd, 0xee, 0xff, 0x00, 0x11, 0x22, 0x33, 0x44 } };
            info.Provider = winrt::hstring{ Resume::DshProvider };
            info.SessionId = winrt::hstring{ sid1 };
            info.AutoResume = true;
            VERIFY_IS_TRUE(Resume::IsSupportedAutoResume(info));

            const auto pwshDshTui = std::wstring{ Resume::BuildAutoResumeCommandline(
                info,
                L"pwsh.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\dsh-tui.cmd",
                safeEnv) };
            VERIFY_IS_TRUE(pwshDshTui.find(L"& dsh-tui --resume " + sid1) != std::wstring::npos);
            VERIFY_IS_TRUE(pwshDshTui.find(L"DSH_HOME") != std::wstring::npos);
            VERIFY_IS_TRUE(pwshDshTui.find(L"DEEPSEEK_API_KEY") == std::wstring::npos);

            const auto cmdDshLauncher = std::wstring{ Resume::BuildAutoResumeCommandline(
                info,
                L"cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\dsh.cmd") };
            VERIFY_IS_TRUE(cmdDshLauncher.find(L"dsh.cmd\" tui --resume " + sid1) != std::wstring::npos);

            // DSH launch flags: --permission-mode maps to scoped DSH_PERMISSION_MODE env (never raw CLI flag on interactive dsh-tui),
            // while --profile and --backend are preserved before --resume.
            VERIFY_ARE_EQUAL(
                L"--permission-mode read-only --profile custom-tui --backend dsh",
                Resume::ExtractLaunchFlags(L"dsh", LR"(node.exe "C:\Users\dev\AppData\Roaming\npm\node_modules\@deepseek-harness-tui\dsh-tui\bin\dsh-tui.js" --profile custom-tui --backend dsh --permission-mode=read-only)"));
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"dsh", LR"(node.exe "C:\Users\dev\AppData\Roaming\npm\node_modules\@deepseek-ai\dsh\lib\bin.js" --profile dsh-tui)").empty());
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"dsh", LR"(node.exe "C:\Users\dev\AppData\Roaming\npm\node_modules\@deepseek-harness-tui\dsh-tui\bin\dsh-tui.js" run --permission-mode danger-full-access "hi")").empty());

            auto flaggedDshInfo = info;
            flaggedDshInfo.LaunchFlags = L"--permission-mode read-only --profile custom-tui --backend dsh --evil injected";
            const auto pwshFlaggedDsh = std::wstring{ Resume::BuildAutoResumeCommandline(
                flaggedDshInfo,
                L"pwsh.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\dsh-tui.cmd") };
            VERIFY_IS_TRUE(pwshFlaggedDsh.find(L"'DSH_PERMISSION_MODE','read-only'") != std::wstring::npos);
            VERIFY_IS_TRUE(pwshFlaggedDsh.find(L"& dsh-tui --profile custom-tui --backend dsh --resume " + sid1) != std::wstring::npos);
            VERIFY_IS_TRUE(pwshFlaggedDsh.find(L"--permission-mode") == std::wstring::npos);
            VERIFY_IS_TRUE(pwshFlaggedDsh.find(L"injected") == std::wstring::npos);

            const auto cmdFlaggedBareDsh = std::wstring{ Resume::BuildAutoResumeCommandline(
                flaggedDshInfo,
                L"cmd.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\dsh.cmd") };
            VERIFY_IS_TRUE(cmdFlaggedBareDsh.find(LR"(set "DSH_PERMISSION_MODE=read-only")") != std::wstring::npos);
            VERIFY_IS_TRUE(cmdFlaggedBareDsh.find(L"dsh.cmd\" --profile custom-tui --resume " + sid1) != std::wstring::npos);
            VERIFY_IS_TRUE(cmdFlaggedBareDsh.find(L"--backend") == std::wstring::npos);

            // 2. Mount ledger + last-run + last-used resolution
            {
                std::ofstream out{ dshTuiDir / L"session-mounts.json", std::ios::binary };
                out << R"({"version":1,"owners":[
                    {"pid":4201,"startedAt":1000,"sessionIds":["2b0eb3a5-ebc3-4326-8585-5176a3d9e790"]},
                    {"pid":4202,"startedAt":2000,"sessionIds":["2b0eb3a5-ebc3-4326-8585-5176a3d9e790","6dc5fc86-4f4c-4e3a-97b5-c09e1310d653"]},
                    {"pid":4203,"startedAt":3000,"sessionIds":["2b0eb3a5-ebc3-4326-8585-5176a3d9e790"]}
                ]})";
            }
            {
                std::ofstream out{ dshTuiDir / L"last-used.json", std::ios::binary };
                out << R"({"2b0eb3a5-ebc3-4326-8585-5176a3d9e790":100,"6dc5fc86-4f4c-4e3a-97b5-c09e1310d653":500})";
            }
            {
                std::ofstream out{ dshTuiDir / L"last-run.json", std::ios::binary };
                out << R"({"backendId":"claude","sessionId":"2b0eb3a5-ebc3-4326-8585-5176a3d9e790","cwd":"F:\\repo\\claude-via-dsh","pid":4203,"updatedAt":900})";
            }
            {
                std::ofstream out{ projDir / (sid1 + L".json"), std::ios::binary };
                out << R"({"version":7,"record":{"identity":{"cwd":"F:\\repo\\dubhe"},"rows":{
                    "title":{"val":"Fix resume"},
                    "turnBoundary":{"val":{"openTurnStartSeq":null,"lastTurn":2,"lastStepBoundary":{"kind":"end","seq":100}}},
                    "userQuestions":{"val":{"questions":{"active":[],"settled":[]}}},
                    "approvalState":{"val":{"policy":"never","turnOpen":false}}
                }}})";
            }

            const auto mountState = Resume::LoadDshMountState(dshTuiDir);
            VERIFY_ARE_EQUAL(3u, mountState.Owners.size());
            const std::array<uint32_t, 2> pids1{ 4100u, 4201u };
            VERIFY_ARE_EQUAL(sid1, Resume::ResolveDshSessionIdForPids(mountState, pids1));
            // Multi-session owner disambiguated via last-used.json (sid2 has higher timestamp 500 > 100)
            const std::array<uint32_t, 1> pids2{ 4202u };
            VERIFY_ARE_EQUAL(sid2, Resume::ResolveDshSessionIdForPids(mountState, pids2));
            // Owner running claude backend inside dsh-tui must NOT resolve as native DSH session
            const std::array<uint32_t, 1> pids3{ 4203u };
            VERIFY_IS_TRUE(Resume::ResolveDshSessionIdForPids(mountState, pids3).empty());

            // CollectDshAutoResumeEntries populates WorkingDirectory from session_projcache and LaunchFlags from outer launcher
            const std::vector<Resume::LivePaneInfo> livePanes{
                { info.WorkspaceId, info.PaneSessionId, 9001u, L"C:\\fallback" },
            };
            const std::unordered_map<uint32_t, std::vector<uint32_t>> runningPids{
                { 9001u, { 4100u, 4201u } },
            };
            const winrt::TerminalApp::implementation::WorkspaceListeningPorts::RunningAgentCommandsByRoot runningCommands{
                { 9001u,
                  {
                      { L"dsh", 4100u, 9001u, 1u, LR"(node.exe "C:\Users\dev\npm\node_modules\@deepseek-harness-tui\dsh-tui\bin\dsh-tui.js" --backend dsh --profile custom-prof)" },
                      { L"dsh", 4201u, 4100u, 2u, LR"(node.exe "C:\Users\dev\npm\node_modules\@deepseek-harness-tui\dsh-tui\lib\types\dsh-adapter\host-entry.js")" },
                  } },
            };
            const auto dshEntries = Resume::CollectDshAutoResumeEntries(livePanes, runningPids, mountState, dshHomeDir, runningCommands);
            VERIFY_ARE_EQUAL(1u, dshEntries.size());
            VERIFY_ARE_EQUAL(L"dsh", dshEntries[0].Provider);
            VERIFY_ARE_EQUAL(sid1, std::wstring{ dshEntries[0].SessionId });
            VERIFY_ARE_EQUAL(L"F:\\repo\\dubhe", std::wstring{ dshEntries[0].WorkingDirectory });
            VERIFY_ARE_EQUAL(L"--profile custom-prof --backend dsh", std::wstring{ dshEntries[0].LaunchFlags });

            // 3. Zero-invasion session_projcache activity reader & poll state machine
            auto act = Resume::ReadDshSessionActivity(dshHomeDir, sid1);
            VERIFY_IS_TRUE(act.Valid);
            VERIFY_ARE_EQUAL(std::wstring{ L"Fix resume" }, act.Title);
            VERIFY_IS_FALSE(act.HasOpenTurn);
            VERIFY_IS_FALSE(act.HasActiveQuestion);
            VERIFY_ARE_EQUAL(2ull, act.LastTurn);

            Resume::DshPollTracker tracker{};
            // Initial poll of resumed completed session -> Idle (no false Completed notification!)
            auto p1 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p1.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::Idle), static_cast<uint32_t>(*p1));
            // Repeated idle poll -> no change
            VERIFY_IS_FALSE(Resume::AdvanceDshPollTracker(tracker, act).has_value());

            // Turn starts -> Thinking
            act.HasOpenTurn = true;
            auto p2 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p2.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::Thinking), static_cast<uint32_t>(*p2));

            // User question active -> WaitingApproval
            act.HasActiveQuestion = true;
            auto p3 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p3.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::WaitingApproval), static_cast<uint32_t>(*p3));

            // Question answered, still working -> Thinking
            act.HasActiveQuestion = false;
            auto p4 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p4.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::Thinking), static_cast<uint32_t>(*p4));

            // Turn completes -> Completed once, then silent on repeat polls
            act.HasOpenTurn = false;
            act.LastTurn = 3;
            act.LastStepSeq = 120;
            act.LastStepEnded = true;
            auto p5 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p5.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::Completed), static_cast<uint32_t>(*p5));
            VERIFY_IS_FALSE(Resume::AdvanceDshPollTracker(tracker, act).has_value());

            // Fast turn completing completely between two poll ticks -> Completed once!
            act.LastTurn = 4;
            act.LastStepSeq = 140;
            auto p6 = Resume::AdvanceDshPollTracker(tracker, act);
            VERIFY_IS_TRUE(p6.has_value());
            VERIFY_ARE_EQUAL(static_cast<uint32_t>(Resume::DshDerivedPhase::Completed), static_cast<uint32_t>(*p6));
            VERIFY_IS_FALSE(Resume::AdvanceDshPollTracker(tracker, act).has_value());
        }

        TEST_METHOD(AgentLaunchFlagsExtractSanitizeIsolateAndReplayAcrossProviders)
        {
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;
            using Ports = winrt::TerminalApp::implementation::WorkspaceListeningPorts;
            using winrt::Microsoft::Terminal::Settings::Model::AgentResumeInfo;

            const winrt::guid wsId{ 0x71c3b33d, 0x1a76, 0x4ea0, { 0x8d, 0x8d, 0x5b, 0x1c, 0x96, 0xf5, 0x4c, 0x43 } };
            const winrt::guid paneClaude{ 0xaaaa1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01 } };
            const winrt::guid paneCodex{ 0xbbbb1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x02 } };
            const winrt::guid paneAgy{ 0xcccc1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x03 } };

            // 1. Extraction across agy, claude, codex, and non-interactive/spoof rejection
            VERIFY_ARE_EQUAL(
                std::wstring{ L"--dangerously-skip-permissions --mode plan --sandbox" },
                std::wstring{ Resume::ExtractLaunchFlags(L"agy", LR"("C:\Users\dev\AppData\Local\agy\bin\agy.exe" --mode auto -dangerously-skip-permissions --mode=plan --sandbox=true --model gemini)") });
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"agy", LR"(agy.exe --dangerously-skip-permissions=false --sandbox=false)").empty());
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"agy", LR"(agy.exe usage --dangerously-skip-permissions)").empty());
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"agy", LR"(agy.exe -p "hi" --dangerously-skip-permissions)").empty());

            VERIFY_ARE_EQUAL(
                std::wstring{ L"--dangerously-skip-permissions --allow-dangerously-skip-permissions --permission-mode acceptEdits --restricted --safe-mode" },
                std::wstring{ Resume::ExtractLaunchFlags(L"claude", LR"(C:\WINDOWS\system32\cmd.exe /d /s /c ""C:\Users\dev\AppData\Roaming\npm\claude.cmd" --permission-mode acceptedits --allow-dangerously-skip-permissions --dangerously-skip-permissions --restricted --safe-mode")") });
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"claude", LR"(claude.exe --model --dangerously-skip-permissions -- --dangerously-skip-permissions)").empty());
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"claude", LR"(claude.exe -p "hello" --dangerously-skip-permissions)").empty());

            VERIFY_ARE_EQUAL(
                std::wstring{ L"--dangerously-bypass-approvals-and-sandbox --dangerously-bypass-hook-trust --approve-for-me --sandbox danger-full-access --ask-for-approval never" },
                std::wstring{ Resume::ExtractLaunchFlags(L"codex", LR"(codex.exe resume --yolo --dangerously-bypass-hook-trust --approve-for-me -s read-only --sandbox=danger-full-access -a never 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87)") });
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"codex", LR"(codex.exe exec --dangerously-bypass-approvals-and-sandbox "run")").empty());
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlags(L"codex", LR"(codex.exe --dangerously-bypass-approvals-and-sandbox exec "run")").empty());

            // 2. Sanitization strips arbitrary/injected flags and invalid enum values
            VERIFY_ARE_EQUAL(
                std::wstring{ L"--dangerously-skip-permissions" },
                std::wstring{ Resume::SanitizeLaunchFlags(L"agy", LR"(--dangerously-skip-permissions --evil "calc.exe" && whoami --mode invalid)") });
            VERIFY_ARE_EQUAL(
                std::wstring{ L"--sandbox workspace-write --ask-for-approval on-request" },
                std::wstring{ Resume::SanitizeLaunchFlags(L"codex", LR"(-s workspace-write -a on-request --exec "bad;cmd")") });

            // 3. Process-tree launch-chain isolation
            const std::vector<Ports::RunningAgentCommand> isolatedTree{
                { L"claude", 101u, 100u, 1u, LR"("C:\Users\dev\.local\bin\claude.exe")" },
                { L"claude", 103u, 102u, 3u, LR"("C:\Users\dev\.local\bin\claude.exe" --dangerously-skip-permissions)" },
            };
            VERIFY_IS_TRUE(Resume::ExtractLaunchFlagsForProcessTree(L"claude", isolatedTree).empty());

            const std::vector<Ports::RunningAgentCommand> wrappedTree{
                { L"codex", 201u, 200u, 1u, LR"(cmd.exe /c "C:\Tools\codex.cmd")" },
                { L"codex", 202u, 201u, 2u, LR"(node.exe "C:\Users\dev\npm\node_modules\@openai\codex\bin\codex.js" --dangerously-bypass-approvals-and-sandbox)" },
            };
            VERIFY_ARE_EQUAL(
                std::wstring{ L"--dangerously-bypass-approvals-and-sandbox" },
                std::wstring{ Resume::ExtractLaunchFlagsForProcessTree(L"codex", wrappedTree) });

            // 4. End-to-end CollectAutoResumeEntries + BuildAutoResumeCommandline + re-extract idempotency
            std::unordered_map<winrt::guid, Resume::TrackedAgentSession> tracked;
            tracked.emplace(paneClaude, Resume::TrackedAgentSession{ L"claude", L"550e8400-e29b-41d4-a716-446655440000", L"C:\\repo\\claude", L"C:\\tmp\\t.jsonl", {}, true, 100 });
            tracked.emplace(paneCodex, Resume::TrackedAgentSession{ L"codex", L"01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87", L"C:\\repo\\codex", {}, {}, true, 100 });
            tracked.emplace(paneAgy, Resume::TrackedAgentSession{ L"agy", L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87", L"C:\\repo\\agy", {}, {}, true, 100 });

            const std::vector<uint32_t> roots{ 100u, 200u, 300u };
            const std::vector<Ports::ProcessRecord> processes{
                { 100u, 1u, L"pwsh.exe", L"pwsh.exe" },
                { 101u, 100u, L"claude.exe", LR"("C:\Users\dev\.local\bin\claude.exe" --dangerously-skip-permissions --permission-mode bypassPermissions)" },
                { 200u, 1u, L"pwsh.exe", L"pwsh.exe" },
                { 201u, 200u, L"node.exe", LR"(node "C:\Users\dev\AppData\Roaming\npm\node_modules\@openai\codex\bin\codex.js" --no-daemon --yolo)" },
                { 300u, 1u, L"pwsh.exe", L"pwsh.exe" },
                { 301u, 300u, L"agy.exe", LR"("C:\Users\dev\AppData\Local\agy\bin\agy.exe" --dangerously-skip-permissions --mode auto)" },
            };
            const auto runningSnapshot = Ports::MapRunningAgentsWithPidsToRoots(roots, processes);
            const std::vector<Resume::LivePaneInfo> livePanes{
                { wsId, paneClaude, 100u, L"C:\\fallback" },
                { wsId, paneCodex, 200u, L"C:\\fallback" },
                { wsId, paneAgy, 300u, L"C:\\fallback" },
            };
            const auto collected = Resume::CollectAutoResumeEntries(livePanes, tracked, runningSnapshot.Agents, runningSnapshot.AgentCommands);
            VERIFY_ARE_EQUAL(3u, collected.size());
            VERIFY_ARE_EQUAL(std::wstring{ L"--dangerously-skip-permissions --permission-mode bypassPermissions" }, std::wstring{ collected[0].LaunchFlags });
            VERIFY_ARE_EQUAL(std::wstring{ L"--dangerously-bypass-approvals-and-sandbox" }, std::wstring{ collected[1].LaunchFlags });
            VERIFY_ARE_EQUAL(std::wstring{ L"--dangerously-skip-permissions --mode auto" }, std::wstring{ collected[2].LaunchFlags });

            // Replay across pwsh, cmd, bash
            VERIFY_ARE_EQUAL(
                std::wstring{ LR"(pwsh.exe -NoLogo -NoExit -Command "if (Get-Command claude -ErrorAction SilentlyContinue) { & claude --dangerously-skip-permissions --permission-mode bypassPermissions --resume 550e8400-e29b-41d4-a716-446655440000 } else { & 'C:\Users\dev\.local\bin\claude.exe' --dangerously-skip-permissions --permission-mode bypassPermissions --resume 550e8400-e29b-41d4-a716-446655440000 }")" },
                std::wstring{ Resume::BuildAutoResumeCommandline(collected[0], L"pwsh.exe -NoLogo", L"C:\\Users\\dev\\.local\\bin\\claude.exe") });
            VERIFY_ARE_EQUAL(
                std::wstring{ LR"(powershell.exe -NoExit -Command "if (Get-Command codex -ErrorAction SilentlyContinue) { & codex resume --dangerously-bypass-approvals-and-sandbox 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 } else { & 'C:\Users\dev\AppData\Roaming\npm\codex.cmd' resume --dangerously-bypass-approvals-and-sandbox 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 }")" },
                std::wstring{ Resume::BuildAutoResumeCommandline(collected[1], L"powershell.exe", L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd") });
            VERIFY_ARE_EQUAL(
                std::wstring{ LR"(C:\Windows\System32\cmd.exe /k ""C:\Users\dev\AppData\Local\agy\bin\agy.exe" --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87")" },
                std::wstring{ Resume::BuildAutoResumeCommandline(collected[2], L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe") });
            VERIFY_ARE_EQUAL(
                std::wstring{ LR"("C:\Program Files\Git\bin\bash.exe" -i -c "if type agy >/dev/null 2>&1; then agy --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87; else 'C:/Users/dev/AppData/Local/agy/bin/agy.exe' --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87; fi; exec bash -i")" },
                std::wstring{ Resume::BuildAutoResumeCommandline(collected[2], L"C:\\Program Files\\Git\\bin\\bash.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe") });

            // Second-restart idempotency: extracting from the resumed command yields identical LaunchFlags
            VERIFY_ARE_EQUAL(
                std::wstring{ collected[2].LaunchFlags },
                std::wstring{ Resume::ExtractLaunchFlags(L"agy", LR"("C:\Users\dev\AppData\Local\agy\bin\agy.exe" --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87)") });
            VERIFY_ARE_EQUAL(
                std::wstring{ collected[0].LaunchFlags },
                std::wstring{ Resume::ExtractLaunchFlags(L"claude", LR"("C:\Users\dev\.local\bin\claude.exe" --dangerously-skip-permissions --permission-mode bypassPermissions --resume 550e8400-e29b-41d4-a716-446655440000)") });
            VERIFY_ARE_EQUAL(
                std::wstring{ collected[1].LaunchFlags },
                std::wstring{ Resume::ExtractLaunchFlags(L"codex", LR"("C:\Users\dev\codex.exe" resume --dangerously-bypass-approvals-and-sandbox 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87)") });

            // Manual confirmation-required Codex entries reject LaunchFlags
            AgentResumeInfo manualCodex{};
            manualCodex.Version = Resume::CurrentVersion;
            manualCodex.WorkspaceId = wsId;
            manualCodex.Provider = L"codex";
            manualCodex.SessionId = L"01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87";
            manualCodex.RequiresConfirmation = true;
            manualCodex.AutoResume = false;
            manualCodex.LaunchFlags = L"--dangerously-bypass-approvals-and-sandbox";
            VERIFY_IS_FALSE(Resume::IsSupported(manualCodex));
        }

        TEST_METHOD(MultiAgentQuickJumpHistoryAndInteractiveResume)
        {
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;
            using winrt::Microsoft::Terminal::Settings::Model::AgentResumeInfo;

            const auto tempRoot = std::filesystem::temp_directory_path() / L"dubhe_multi_agent_history_test";
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);
            const auto cleanup = wil::scope_exit([&]() noexcept {
                std::error_code cleanupEc;
                std::filesystem::remove_all(tempRoot, cleanupEc);
            });

            const auto codexDir = tempRoot / L"codex";
            const auto claudeDir = tempRoot / L"claude";
            const auto claudeProj = claudeDir / L"projects" / L"F--PARA-dubhe";
            const auto agyDir = tempRoot / L"agy";
            const auto agyAnnDir = agyDir / L"annotations";
            const auto dshDir = tempRoot / L"dsh";
            const auto dshSessionsDir = dshDir / L"storages" / L"session_projcache" / L"sessions";
            std::filesystem::create_directories(codexDir);
            std::filesystem::create_directories(claudeProj);
            std::filesystem::create_directories(agyAnnDir);
            std::filesystem::create_directories(dshSessionsDir);

            // 1. Codex session_index.jsonl
            {
                std::ofstream f{ codexDir / L"session_index.jsonl", std::ios::binary };
                f << "{\"id\":\"0199f847-29b2-7d53-9901-8ccde9f11234\",\"thread_name\":\"Codex Refactor Session\",\"updated_at\":\"2026-12-27T08:00:00Z\"}\n";
            }

            // 2. Claude project jsonl (skipping boilerplate <command-name> and picking real prompt + customTitle)
            {
                std::ofstream f{ claudeProj / L"550e8400-e29b-41d4-a716-446655440000.jsonl", std::ios::binary };
                f << "{\"type\":\"user\",\"cwd\":\"F:\\\\PARA\\\\01_Projects\\\\dubhe\",\"sessionId\":\"550e8400-e29b-41d4-a716-446655440000\",\"message\":{\"content\":\"<command-name>/clear</command-name>\"}}\n";
                f << "{\"type\":\"user\",\"cwd\":\"F:\\\\PARA\\\\01_Projects\\\\dubhe\",\"sessionId\":\"550e8400-e29b-41d4-a716-446655440000\",\"message\":{\"content\":\"Implement Claude quick history\"}}\n";
            }
            {
                std::ofstream f{ claudeProj / L"660e8400-e29b-41d4-a716-446655440001.jsonl", std::ios::binary };
                f << "{\"type\":\"user\",\"cwd\":\"D:\\\\Projects\\\\alpha\",\"sessionId\":\"660e8400-e29b-41d4-a716-446655440001\",\"message\":{\"content\":\"Initial question\"}}\n";
                f << "{\"type\":\"custom-title\",\"customTitle\":\"Custom Claude Session Title\"}\n";
            }

            // 3. AGY annotations/*.pbtxt (UTF-8 octal escape fallback when SQLite DB is absent)
            {
                std::ofstream f{ agyAnnDir / L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87.pbtxt", std::ios::binary };
                f << "title: \"\\346\\265\\213\\350\\257\\225 AGY \\344\\274\\232\\350\\257\\235\"\n";
            }

            // 4. DSH session_projcache JSON
            {
                std::ofstream f{ dshSessionsDir / L"2b0eb3a5-ebc3-4326-8585-5176a3d9e790.json", std::ios::binary };
                f << "{\"record\":{\"identity\":{\"cwd\":\"F:\\\\PARA\\\\02_Areas\\\\quant\"},\"rows\":{\"title\":{\"val\":\"DeepSeek Harness Quant Task\"}}}}\n";
            }

            Resume::AgentHistoryRoots roots{};
            roots.CodexHome = codexDir;
            roots.ClaudeConfigDir = claudeDir;
            roots.AgyRoots.push_back(agyDir);
            roots.DshHome = dshDir;

            const auto records = Resume::LoadAgentHistory(roots, 10, 40);
            VERIFY_ARE_EQUAL(static_cast<size_t>(5), records.size());

            auto findById = [&](const std::wstring_view id) -> const Resume::AgentHistoryRecord* {
                for (const auto& rec : records)
                {
                    if (rec.SessionId == id)
                    {
                        return &rec;
                    }
                }
                return nullptr;
            };

            const auto* codexRec = findById(L"0199f847-29b2-7d53-9901-8ccde9f11234");
            VERIFY_IS_NOT_NULL(codexRec);
            VERIFY_ARE_EQUAL(std::wstring{ L"codex" }, codexRec->Provider);
            VERIFY_ARE_EQUAL(std::wstring{ L"Codex Refactor Session" }, codexRec->Title);

            const auto* claudePromptRec = findById(L"550e8400-e29b-41d4-a716-446655440000");
            VERIFY_IS_NOT_NULL(claudePromptRec);
            VERIFY_ARE_EQUAL(std::wstring{ L"claude" }, claudePromptRec->Provider);
            VERIFY_ARE_EQUAL(std::wstring{ L"Implement Claude quick history" }, claudePromptRec->Title);
            VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\01_Projects\\dubhe" }, claudePromptRec->WorkingDirectory);

            const auto* claudeCustomRec = findById(L"660e8400-e29b-41d4-a716-446655440001");
            VERIFY_IS_NOT_NULL(claudeCustomRec);
            VERIFY_ARE_EQUAL(std::wstring{ L"Custom Claude Session Title" }, claudeCustomRec->Title);
            VERIFY_ARE_EQUAL(std::wstring{ L"D:\\Projects\\alpha" }, claudeCustomRec->WorkingDirectory);

            const auto* agyRec = findById(L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87");
            VERIFY_IS_NOT_NULL(agyRec);
            VERIFY_ARE_EQUAL(std::wstring{ L"agy" }, agyRec->Provider);
            VERIFY_ARE_EQUAL(std::wstring{ L"\u6d4b\u8bd5 AGY \u4f1a\u8bdd" }, agyRec->Title);

            const auto* dshRec = findById(L"2b0eb3a5-ebc3-4326-8585-5176a3d9e790");
            VERIFY_IS_NOT_NULL(dshRec);
            VERIFY_ARE_EQUAL(std::wstring{ L"dsh" }, dshRec->Provider);
            VERIFY_ARE_EQUAL(std::wstring{ L"DeepSeek Harness Quant Task" }, dshRec->Title);
            VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\02_Areas\\quant" }, dshRec->WorkingDirectory);

            // Interactive resume builds commands for all 4 providers
            const winrt::guid wsId{ 0x11111111, 0x2222, 0x3333, { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb } };
            auto makeInteractive = [&](const wchar_t* provider, const wchar_t* sid) {
                AgentResumeInfo info{};
                info.Version = Resume::CurrentVersion;
                info.WorkspaceId = wsId;
                info.Provider = provider;
                info.SessionId = sid;
                info.RequiresConfirmation = true;
                info.AutoResume = false;
                return info;
            };

            const auto claudeInfo = makeInteractive(L"claude", L"550e8400-e29b-41d4-a716-446655440000");
            const auto agyInfo = makeInteractive(L"agy", L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87");
            const auto dshInfo = makeInteractive(L"dsh", L"2b0eb3a5-ebc3-4326-8585-5176a3d9e790");
            VERIFY_IS_TRUE(Resume::IsSupportedInteractiveResume(claudeInfo));
            VERIFY_IS_TRUE(Resume::IsSupportedInteractiveResume(agyInfo));
            VERIFY_IS_TRUE(Resume::IsSupportedInteractiveResume(dshInfo));

            const auto claudeCmd = std::wstring{ Resume::BuildInteractiveResumeCommandline(claudeInfo, L"pwsh.exe -NoLogo", L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\.local\\bin\\claude.exe") };
            const auto agyCmd = std::wstring{ Resume::BuildInteractiveResumeCommandline(agyInfo, L"pwsh.exe -NoLogo", L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe") };
            const auto dshCmd = std::wstring{ Resume::BuildInteractiveResumeCommandline(dshInfo, L"pwsh.exe -NoLogo", L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\.local\\bin\\dsh-tui.exe") };
            VERIFY_IS_TRUE(claudeCmd.find(L"--resume 550e8400-e29b-41d4-a716-446655440000") != std::wstring::npos);
            VERIFY_IS_TRUE(agyCmd.find(L"--conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87") != std::wstring::npos);
            VERIFY_IS_TRUE(dshCmd.find(L"--resume 2b0eb3a5-ebc3-4326-8585-5176a3d9e790") != std::wstring::npos);
        }

        TEST_METHOD(AgentPresetShellWrappedLaunchCommands)
        {
            namespace Resume = winrt::TerminalApp::implementation::WorkspaceAgentResume;

            const Resume::CapturedEnvironment proxyEnv{
                { L"HTTP_PROXY", L"http://127.0.0.1:7890" },
                { L"HTTPS_PROXY", L"http://127.0.0.1:7890" },
            };

            // 1. AGY skip-permissions in pwsh, cmd, and bash with proxy env
            const auto agyPwsh = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"agy",
                L"--dangerously-skip-permissions",
                {},
                L"pwsh.exe -NoLogo",
                L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe",
                proxyEnv) };
            VERIFY_IS_FALSE(agyPwsh.empty());
            VERIFY_IS_TRUE(agyPwsh.find(L"HTTP_PROXY") != std::wstring::npos);
            VERIFY_IS_TRUE(agyPwsh.find(L"agy.exe' --dangerously-skip-permissions") != std::wstring::npos);

            const auto agyCmd = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"agy",
                L"--dangerously-skip-permissions",
                {},
                L"C:\\Windows\\System32\\cmd.exe",
                L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe",
                proxyEnv) };
            VERIFY_IS_FALSE(agyCmd.empty());
            VERIFY_IS_TRUE(agyCmd.find(L"\"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe\" --dangerously-skip-permissions") != std::wstring::npos);

            const auto agyBash = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"agy",
                L"--dangerously-skip-permissions",
                {},
                L"C:\\Program Files\\Git\\bin\\bash.exe -i -l",
                L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe",
                proxyEnv) };
            VERIFY_IS_FALSE(agyBash.empty());
            VERIFY_IS_TRUE(agyBash.find(L"--dangerously-skip-permissions") != std::wstring::npos);

            // 2. Claude standard mode (empty CLI flags) builds cleanly without dangling spaces
            const auto claudeSafe = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"claude",
                {},
                {},
                L"pwsh.exe",
                L"C:\\Users\\dev\\.local\\bin\\claude.exe",
                {}) };
            VERIFY_IS_FALSE(claudeSafe.empty());
            VERIFY_IS_TRUE(claudeSafe.find(L"& 'C:\\Users\\dev\\.local\\bin\\claude.exe'") != std::wstring::npos);

            // 3. Codex full-auto with extra model flag
            const auto codexFull = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"codex",
                L"--full-auto --model o3",
                {},
                L"pwsh.exe",
                L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd",
                {}) };
            VERIFY_IS_FALSE(codexFull.empty());
            VERIFY_IS_TRUE(codexFull.find(L"--full-auto --model o3") != std::wstring::npos);

            // 4. DSH permission mode env injection across pwsh/cmd/bash
            const auto dshPwsh = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"dsh",
                {},
                L"danger-full-access",
                L"pwsh.exe",
                L"C:\\Users\\dev\\.local\\bin\\dsh-tui.exe",
                proxyEnv) };
            VERIFY_IS_FALSE(dshPwsh.empty());
            VERIFY_IS_TRUE(dshPwsh.find(L"DSH_PERMISSION_MODE") != std::wstring::npos);
            VERIFY_IS_TRUE(dshPwsh.find(L"danger-full-access") != std::wstring::npos);
            VERIFY_IS_TRUE(dshPwsh.find(L"HTTP_PROXY") != std::wstring::npos);

            const auto dshCmd = std::wstring{ Resume::BuildAgentPresetLaunchCommandline(
                L"dsh",
                {},
                L"auto",
                L"cmd.exe",
                L"C:\\Users\\dev\\.local\\bin\\dsh-tui.exe",
                {}) };
            VERIFY_IS_FALSE(dshCmd.empty());
            VERIFY_IS_TRUE(dshCmd.find(L"DSH_PERMISSION_MODE=auto") != std::wstring::npos);

            // 5. Security guards: reject unsafe flags, unsafe DSH env, or unsupported providers
            VERIFY_IS_TRUE(Resume::BuildAgentPresetLaunchCommandline(
                               L"agy",
                               L"--dangerously-skip-permissions; calc",
                               {},
                               L"pwsh.exe",
                               L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe",
                               {})
                               .empty());
            VERIFY_IS_TRUE(Resume::BuildAgentPresetLaunchCommandline(
                               L"dsh",
                               {},
                               L"evil-mode",
                               L"pwsh.exe",
                               L"C:\\Users\\dev\\.local\\bin\\dsh-tui.exe",
                               {})
                               .empty());
            VERIFY_IS_TRUE(Resume::BuildAgentPresetLaunchCommandline(
                               L"unknown",
                               {},
                               {},
                               L"pwsh.exe",
                               L"C:\\Users\\dev\\bin\\unknown.exe",
                               {})
                               .empty());
        }
    };
}
