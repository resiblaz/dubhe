// Licensed under the MIT license.
//
// Local copies of the Antigravity CLI (agy) Google sign-ins and the code that
// moves them through Windows Credential Manager.
//
// agy owns the sign-in flow and stores exactly one login for the current
// Windows user: a generic credential named "gemini:antigravity". Switching
// accounts means replacing that one value with a copy taken earlier. The
// copies live next to the other Dubhe state and are protected with DPAPI.
// Nothing here talks to the network or to Google: account identity comes from
// the local id_token / id_token_email only, and sign-in or renewal stays with
// agy. Removing a saved account never signs agy out.
#pragma once

#include "AgyAccountsPane.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace TerminalApp::AgyAccounts
{
    struct IdentityClaims
    {
        std::wstring Subject;
        std::wstring Email;
        std::wstring Name;
        std::wstring Picture;
    };

    // One login value as agy stores it. Raw is what the credential store held;
    // Json is the decoded JSON object (agy on Windows stores bare JSON, the
    // go-keyring-base64: wrapper is accepted for copies made on macOS).
    struct Credential
    {
        std::wstring Json;
        std::wstring RefreshToken;
        std::optional<IdentityClaims> Claims;
        std::wstring Email;
    };

    std::optional<Credential> ParseCredential(std::wstring_view raw);
    std::optional<IdentityClaims> ParseIdToken(std::wstring_view idToken);
    std::wstring EmailAccountId(std::wstring_view email);

    struct EncodedLogin
    {
        std::wstring Json;
        std::wstring RefreshToken;
    };

    // Serializes a saved login for CredWriteW. Windows Credential Manager caps a
    // credential blob at 2560 bytes, so an oversized id_token is replaced by its
    // email the same way agy 1.5 does. Throws std::runtime_error when the login
    // cannot fit even then.
    EncodedLogin EncodeLoginForWindows(std::wstring_view credentialJson);

    // Raw access to the single agy login. Split from AccountManager so tests can
    // exercise switching against an in-memory store and never touch the real one.
    class LoginStore
    {
    public:
        virtual ~LoginStore() = default;
        virtual std::optional<std::wstring> Read() = 0;
        virtual void Write(std::wstring_view value) = 0;
    };

    // Windows Credential Manager, target "<service>:<account>".
    std::shared_ptr<LoginStore> MakeWindowsCredentialStore(std::wstring service = L"gemini",
                                                          std::wstring account = L"antigravity");

    struct AccountRecord
    {
        std::wstring Id;
        std::wstring Email;
        std::wstring Name;
        std::wstring Picture;
        std::wstring CredentialJson;
        int64_t AuthenticatedAt = 0;
        bool RequiresReauth = false;
    };

    struct StoreData
    {
        std::map<std::wstring, AccountRecord> Accounts;
        std::vector<std::wstring> Dismissed;
        std::map<std::wstring, std::wstring> DismissedEmails;
    };

    struct AbsorbResult
    {
        bool Changed = false;
        std::optional<std::wstring> Current;
    };

    // Identifies the local login. "sub" from id_token wins for a login that has
    // never been seen; an already saved account is matched by refresh token first
    // and by email second, so an account keeps its id when agy changes formats.
    std::optional<IdentityClaims> Identify(const StoreData& data, const Credential& credential);

    // Merges a live login into the saved copies. With importDismissed, an account
    // the user removed from Dubhe is taken back instead of being lost by a switch.
    AbsorbResult Absorb(StoreData& data, const Credential& credential, bool importDismissed);

    class AccountManager final : public AccountProvider
    {
    public:
        AccountManager(std::filesystem::path storePath, std::shared_ptr<LoginStore> login);
        ~AccountManager() override = default;

        AccountList List() override;
        uint64_t AddAccount() override;
        void RemoveAccount(std::wstring_view id) override;
        std::unique_ptr<SwitchTransaction> BeginSwitch() override;

    private:
        enum class LiveKind
        {
            None,
            Known,
            Unrecognized
        };

        struct LiveLogin
        {
            LiveKind Kind = LiveKind::None;
            Credential Value;
            std::wstring Raw;
        };

        class SwitchOperation;

        LiveLogin _ReadLive();
        std::optional<std::wstring> _AbsorbLive(const LiveLogin& live, bool importDismissed);
        AccountList _Snapshot(const std::optional<std::wstring>& current) const;
        void _Load();
        void _Save();
        void _Stash(std::wstring_view raw);
        void _SetAsideStore() noexcept;

        std::filesystem::path _storePath;
        std::shared_ptr<LoginStore> _login;
        mutable std::mutex _mutex;
        StoreData _store;
        uint64_t _revision = 0;
    };

    // Process-wide provider shared by every window, so switches from different
    // windows serialize on the same lock. Returns null when local storage is
    // unavailable; the page then falls back to opening the official sign-in.
    std::shared_ptr<AccountProvider> SharedAccountProvider();
}
