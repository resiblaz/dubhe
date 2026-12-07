// Licensed under the MIT license.

#include "pch.h"
#include "AgyAccountStore.h"
#include "AgyQuota.h"

#include <dpapi.h>
#include <shlobj.h>
#include <wincred.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <stdexcept>

// The static TerminalApp library is linked into apps and test hosts that do not
// otherwise call these APIs.
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "crypt32.lib")

using namespace winrt::Windows::Data::Json;

namespace TerminalApp::AgyAccounts
{
    namespace
    {
        constexpr std::wstring_view GoKeyringPrefix{ L"go-keyring-base64:" };
        constexpr size_t WindowsCredentialBlobLimit = 2560;
        constexpr std::string_view StoreMagic{ "DUBHEAGY1" };

        std::wstring Trim(std::wstring_view text)
        {
            const auto first = text.find_first_not_of(L" \t\r\n");
            if (first == std::wstring_view::npos)
            {
                return {};
            }
            const auto last = text.find_last_not_of(L" \t\r\n");
            return std::wstring{ text.substr(first, last - first + 1) };
        }

        bool SameText(std::wstring_view left, std::wstring_view right) noexcept
        {
            return left.size() == right.size() &&
                   std::equal(left.begin(), left.end(), right.begin(), [](wchar_t a, wchar_t b) {
                       return std::towlower(a) == std::towlower(b);
                   });
        }

        std::optional<std::string> DecodeBase64(std::wstring_view text)
        {
            std::string result;
            result.reserve(text.size() * 3 / 4);
            unsigned int value = 0;
            int bits = -8;
            for (const auto character : text)
            {
                int digit = 0;
                if (character >= L'A' && character <= L'Z')
                {
                    digit = character - L'A';
                }
                else if (character >= L'a' && character <= L'z')
                {
                    digit = character - L'a' + 26;
                }
                else if (character >= L'0' && character <= L'9')
                {
                    digit = character - L'0' + 52;
                }
                else if (character == L'+' || character == L'-')
                {
                    digit = 62;
                }
                else if (character == L'/' || character == L'_')
                {
                    digit = 63;
                }
                else if (character == L'=')
                {
                    break;
                }
                else if (character == L'\r' || character == L'\n' || character == L' ' || character == L'\t')
                {
                    continue;
                }
                else
                {
                    return std::nullopt;
                }
                value = (value << 6) | static_cast<unsigned int>(digit);
                bits += 6;
                if (bits >= 0)
                {
                    result.push_back(static_cast<char>((value >> bits) & 0xFF));
                    bits -= 8;
                }
            }
            return result;
        }

        std::optional<std::wstring> GetString(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            if (!value || value.ValueType() != JsonValueType::String)
            {
                return std::nullopt;
            }
            const auto text = value.GetString();
            return std::wstring{ text.c_str(), text.size() };
        }

        std::optional<double> GetNumber(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            if (!value || value.ValueType() != JsonValueType::Number)
            {
                return std::nullopt;
            }
            return value.GetNumber();
        }

        std::optional<bool> GetBoolean(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            if (!value || value.ValueType() != JsonValueType::Boolean)
            {
                return std::nullopt;
            }
            return value.GetBoolean();
        }

        JsonObject GetObject(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            return value && value.ValueType() == JsonValueType::Object ? value.GetObject() : JsonObject{ nullptr };
        }

        JsonArray GetArray(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            return value && value.ValueType() == JsonValueType::Array ? value.GetArray() : JsonArray{ nullptr };
        }

        struct CorruptStoreError final : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        bool ProcessShutdownInProgress() noexcept
        {
            using Fn = BOOLEAN(NTAPI*)();
            if (const auto ntdll = GetModuleHandleW(L"ntdll.dll"))
            {
                if (const auto fn = reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlDllShutdownInProgress")))
                {
                    return fn() != FALSE;
                }
            }
            return false;
        }

        std::optional<JsonObject> DecodeCredentialObject(std::wstring_view raw)
        {
            auto text = Trim(raw);
            if (text.empty())
            {
                return std::nullopt;
            }
            if (text.starts_with(GoKeyringPrefix))
            {
                const auto bytes = DecodeBase64(std::wstring_view{ text }.substr(GoKeyringPrefix.size()));
                if (!bytes)
                {
                    return std::nullopt;
                }
                try
                {
                    text = winrt::to_hstring(*bytes);
                }
                catch (...)
                {
                    return std::nullopt;
                }
            }
            try
            {
                JsonObject object{ nullptr };
                if (!JsonObject::TryParse(winrt::hstring{ text }, object) || !object)
                {
                    return std::nullopt;
                }
                return object;
            }
            catch (...)
            {
                return std::nullopt;
            }
        }

        // agy 1.5 `/logout` may leave metadata-only JSON (e.g. writer_id / auth_method / empty token)
        // in the credential store. Treat it as signed out rather than stashing or restoring it.
        bool IsLoggedOutMetadata(const JsonObject& object)
        {
            const auto tokenValue = object.TryLookup(L"token");
            if (!tokenValue || tokenValue.ValueType() == JsonValueType::Null)
            {
                return true;
            }
            if (tokenValue.ValueType() != JsonValueType::Object)
            {
                return false;
            }
            const auto token = tokenValue.GetObject();
            if (const auto refresh = GetString(token, L"refresh_token"); refresh && !refresh->empty())
            {
                return false;
            }
            if (const auto access = GetString(token, L"access_token"); access && !access->empty())
            {
                return false;
            }
            return token.Size() == 0;
        }

        std::wstring Stringify(const JsonObject& object)
        {
            const auto text = object.Stringify();
            return std::wstring{ text.c_str(), text.size() };
        }

        size_t Utf8Length(std::wstring_view text)
        {
            return winrt::to_string(winrt::hstring{ text }).size();
        }

        int64_t NowSeconds()
        {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        int64_t NowMilliseconds()
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        bool Fill(std::wstring& slot, std::wstring_view value)
        {
            if (value.empty() || slot == value)
            {
                return false;
            }
            slot.assign(value);
            return true;
        }

        std::string Protect(std::string_view plaintext)
        {
            DATA_BLOB input{};
            input.cbData = static_cast<DWORD>(plaintext.size());
            input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
            DATA_BLOB output{};
            if (!CryptProtectData(&input,
                                  L"Dubhe Antigravity account copies",
                                  nullptr,
                                  nullptr,
                                  nullptr,
                                  CRYPTPROTECT_UI_FORBIDDEN,
                                  &output))
            {
                winrt::throw_last_error();
            }
            const auto freeOutput = wil::scope_exit([&]() noexcept { LocalFree(output.pbData); });
            std::string result{ StoreMagic };
            result.append(reinterpret_cast<const char*>(output.pbData), output.cbData);
            return result;
        }

        std::string Unprotect(std::string_view stored)
        {
            if (stored.size() <= StoreMagic.size() || stored.substr(0, StoreMagic.size()) != StoreMagic)
            {
                throw CorruptStoreError("Antigravity account store has an unknown format");
            }
            DATA_BLOB input{};
            input.cbData = static_cast<DWORD>(stored.size() - StoreMagic.size());
            input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(stored.data() + StoreMagic.size()));
            DATA_BLOB output{};
            if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
            {
                throw CorruptStoreError("Antigravity account store could not be decrypted");
            }
            const auto freeOutput = wil::scope_exit([&]() noexcept { LocalFree(output.pbData); });
            return std::string{ reinterpret_cast<const char*>(output.pbData), output.cbData };
        }

        std::string ReadFileBytes(const std::filesystem::path& path)
        {
            wil::unique_hfile file{ CreateFileW(path.c_str(),
                                                GENERIC_READ,
                                                FILE_SHARE_READ | FILE_SHARE_DELETE,
                                                nullptr,
                                                OPEN_EXISTING,
                                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                                                nullptr) };
            THROW_LAST_ERROR_IF(!file);
            LARGE_INTEGER size{};
            THROW_IF_WIN32_BOOL_FALSE(GetFileSizeEx(file.get(), &size));
            if (size.QuadPart <= 0)
            {
                return {};
            }
            if (size.QuadPart > 16 * 1024 * 1024)
            {
                throw CorruptStoreError("Antigravity account store is unexpectedly large");
            }
            std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
            DWORD read = 0;
            THROW_IF_WIN32_BOOL_FALSE(ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr));
            THROW_HR_IF(HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), read != bytes.size());
            return bytes;
        }

        std::optional<std::string> TryReadSharedFileBytes(const std::filesystem::path& path) noexcept
        {
            try
            {
                wil::unique_hfile file{ CreateFileW(path.c_str(),
                                                    GENERIC_READ,
                                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                    nullptr,
                                                    OPEN_EXISTING,
                                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                                                    nullptr) };
                if (!file)
                {
                    return std::nullopt;
                }
                LARGE_INTEGER size{};
                if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > 16 * 1024 * 1024)
                {
                    return std::nullopt;
                }
                std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
                DWORD read = 0;
                if (!ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) || read != bytes.size())
                {
                    return std::nullopt;
                }
                return bytes;
            }
            catch (...)
            {
                return std::nullopt;
            }
        }

        std::wstring NewId()
        {
            GUID id{};
            THROW_IF_FAILED(CoCreateGuid(&id));
            return std::wstring{ winrt::to_hstring(winrt::guid{ id }) };
        }

        void WriteFileAtomic(const std::filesystem::path& path, std::string_view bytes, bool replaceExisting = false)
        {
            if (const auto parent = path.parent_path(); !parent.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(parent, ec);
                if (ec)
                {
                    throw std::runtime_error("Could not create the Antigravity account directory");
                }
            }
            const auto temporary = path.wstring() + L".tmp-" + NewId();
            const auto cleanup = wil::scope_exit([&]() noexcept { DeleteFileW(temporary.c_str()); });
            {
                wil::unique_hfile file{ CreateFileW(temporary.c_str(),
                                                    GENERIC_WRITE,
                                                    0,
                                                    nullptr,
                                                    CREATE_NEW,
                                                    FILE_ATTRIBUTE_NORMAL,
                                                    nullptr) };
                THROW_LAST_ERROR_IF(!file);
                DWORD written = 0;
                THROW_IF_WIN32_BOOL_FALSE(WriteFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr));
                if (written != bytes.size())
                {
                    throw std::runtime_error("Could not write the Antigravity account store");
                }
                THROW_IF_WIN32_BOOL_FALSE(FlushFileBuffers(file.get()));
            }
            if (replaceExisting)
            {
                // Preserve the native token file's ACL. Never create it for a CLI-only installation.
                THROW_IF_WIN32_BOOL_FALSE(ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr));
            }
            else
            {
                THROW_IF_WIN32_BOOL_FALSE(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
            }
        }

        class WindowsCredentialStore final : public LoginStore
        {
        public:
            WindowsCredentialStore(std::wstring service, std::wstring account) :
                _target{ service + L":" + account },
                _account{ std::move(account) }
            {
            }

            std::optional<std::wstring> Read() override
            {
                CREDENTIALW* raw = nullptr;
                if (!CredReadW(_target.c_str(), CRED_TYPE_GENERIC, 0, &raw))
                {
                    const auto error = GetLastError();
                    if (error == ERROR_NOT_FOUND)
                    {
                        return std::nullopt;
                    }
                    THROW_WIN32(error);
                }
                const auto release = wil::scope_exit([&]() noexcept {
                    if (raw)
                    {
                        CredFree(raw);
                    }
                });
                const auto& credential = *raw;
                if (!credential.CredentialBlob || credential.CredentialBlobSize == 0)
                {
                    return std::nullopt;
                }
                const std::string_view bytes{ reinterpret_cast<const char*>(credential.CredentialBlob), credential.CredentialBlobSize };
                const auto text = winrt::to_hstring(bytes);
                return std::wstring{ text.c_str(), text.size() };
            }

            void Write(std::wstring_view value) override
            {
                const auto bytes = winrt::to_string(winrt::hstring{ value });
                if (bytes.empty() || bytes.size() > WindowsCredentialBlobLimit)
                {
                    throw std::runtime_error("Antigravity login data does not fit in Windows Credential Manager");
                }
                CREDENTIALW credential{};
                credential.Type = CRED_TYPE_GENERIC;
                credential.TargetName = const_cast<LPWSTR>(_target.c_str());
                credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
                credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(bytes.data()));
                credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
                credential.UserName = const_cast<LPWSTR>(_account.c_str());
                if (!CredWriteW(&credential, 0))
                {
                    winrt::throw_last_error();
                }
            }

            void Clear() override
            {
                if (!CredDeleteW(_target.c_str(), CRED_TYPE_GENERIC, 0))
                {
                    const auto error = GetLastError();
                    THROW_WIN32_IF(error, error != ERROR_NOT_FOUND);
                }
            }

        private:
            std::wstring _target;
            std::wstring _account;
        };
    }

    std::optional<IdentityClaims> ParseIdToken(std::wstring_view idToken)
    {
        try
        {
            const auto first = idToken.find(L'.');
            if (first == std::wstring_view::npos)
            {
                return std::nullopt;
            }
            const auto second = idToken.find(L'.', first + 1);
            const auto payload = idToken.substr(first + 1, second == std::wstring_view::npos ? std::wstring_view::npos : second - first - 1);
            const auto bytes = DecodeBase64(payload);
            if (!bytes)
            {
                return std::nullopt;
            }
            const auto text = winrt::to_hstring(*bytes);
            JsonObject object{ nullptr };
            if (!JsonObject::TryParse(text, object) || !object)
            {
                return std::nullopt;
            }
            auto subject = GetString(object, L"sub");
            if (!subject || subject->empty())
            {
                return std::nullopt;
            }
            IdentityClaims claims;
            claims.Subject = std::move(*subject);
            if (auto value = GetString(object, L"email"))
            {
                claims.Email = std::move(*value);
            }
            if (auto value = GetString(object, L"name"))
            {
                claims.Name = std::move(*value);
            }
            if (auto value = GetString(object, L"picture"))
            {
                claims.Picture = std::move(*value);
            }
            return claims;
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    std::wstring EmailAccountId(std::wstring_view email)
    {
        const auto trimmed = Trim(email);
        std::wstring lowered;
        lowered.reserve(trimmed.size());
        for (const auto character : trimmed)
        {
            lowered.push_back(static_cast<wchar_t>(std::towlower(character)));
        }
        return L"email:" + lowered;
    }

    std::optional<Credential> ParseCredential(std::wstring_view raw)
    {
        const auto decoded = DecodeCredentialObject(raw);
        if (!decoded)
        {
            return std::nullopt;
        }
        try
        {
            const auto& object = *decoded;
            const auto tokenObject = GetObject(object, L"token");
            if (!tokenObject)
            {
                return std::nullopt;
            }
            auto refresh = GetString(tokenObject, L"refresh_token");
            if (!refresh || refresh->empty())
            {
                return std::nullopt;
            }
            Credential result;
            // Store one canonical form so a login that was saved and reloaded
            // compares equal to the same login read back from agy.
            result.Json = Stringify(object);
            result.RefreshToken = std::move(*refresh);
            if (auto idToken = GetString(object, L"id_token"); idToken && !idToken->empty())
            {
                result.Claims = ParseIdToken(*idToken);
            }
            if (auto email = GetString(object, L"id_token_email"))
            {
                result.TokenEmail = Trim(*email);
            }
            return result;
        }
        catch (...)
        {
            return std::nullopt;
        }
    }

    EncodedLogin EncodeLoginForWindows(std::wstring_view credentialJson)
    {
        const auto credential = ParseCredential(credentialJson);
        if (!credential)
        {
            throw std::runtime_error("The saved Antigravity login has no refresh token");
        }
        JsonObject object{ nullptr };
        if (!JsonObject::TryParse(winrt::hstring{ credential->Json }, object) || !object)
        {
            throw std::runtime_error("The saved Antigravity login is not a JSON object");
        }
        auto json = Stringify(object);
        if (Utf8Length(json) <= WindowsCredentialBlobLimit)
        {
            return { std::move(json), credential->RefreshToken };
        }

        // Windows Credential Manager stores at most 2560 bytes. agy 1.5 itself
        // drops an oversized id_token in favour of its email; the refresh token
        // is what agy needs to restore the session.
        if (object.HasKey(L"id_token"))
        {
            if (credential->TokenEmail.empty() && credential->Claims && !credential->Claims->Email.empty())
            {
                object.Insert(L"id_token_email", JsonValue::CreateStringValue(winrt::hstring{ credential->Claims->Email }));
            }
            object.Remove(L"id_token");
        }
        json = Stringify(object);
        if (Utf8Length(json) > WindowsCredentialBlobLimit)
        {
            throw std::runtime_error("The saved Antigravity login is too large for Windows Credential Manager");
        }
        return { std::move(json), credential->RefreshToken };
    }

    std::shared_ptr<LoginStore> MakeWindowsCredentialStore(std::wstring service, std::wstring account)
    {
        return std::make_shared<WindowsCredentialStore>(std::move(service), std::move(account));
    }

    std::optional<IdentityClaims> Identify(const StoreData& data, const Credential& credential)
    {
        if (credential.RefreshToken.empty())
        {
            return std::nullopt;
        }

        const auto liveEmail = !credential.TokenEmail.empty() ?
                                   credential.TokenEmail :
                                   (credential.Claims ? Trim(credential.Claims->Email) : std::wstring{});

        // Match CC Switch identify(): if the credential carries an `id_token` `sub` that already
        // exists in saved or dismissed accounts, exact `sub` takes priority over email/token fallback.
        const bool hasSubject = credential.Claims && !credential.Claims->Subject.empty();
        if (hasSubject)
        {
            const auto& sub = credential.Claims->Subject;
            const bool knownSub = data.Accounts.contains(sub) ||
                                  std::ranges::any_of(data.Dismissed, [&](const std::wstring& value) { return SameText(value, sub); });
            if (knownSub)
            {
                auto claims = *credential.Claims;
                if (claims.Email.empty())
                {
                    claims.Email = liveEmail;
                }
                return claims;
            }
        }

        const auto make = [&credential, &liveEmail](std::wstring_view id, std::wstring_view storedEmail) {
            IdentityClaims claims;
            claims.Subject = std::wstring{ id };
            claims.Email = !liveEmail.empty() ? liveEmail : std::wstring{ storedEmail };
            if (credential.Claims)
            {
                if (!credential.Claims->Email.empty())
                {
                    claims.Email = credential.Claims->Email;
                }
                claims.Name = credential.Claims->Name;
                claims.Picture = credential.Claims->Picture;
            }
            return claims;
        };

        for (const auto& [id, account] : data.Accounts)
        {
            if (const auto stored = ParseCredential(account.CredentialJson); stored && stored->RefreshToken == credential.RefreshToken)
            {
                return make(id, account.Email);
            }
        }
        // Match by email: for agy 1.5 email-only logins (no `sub`), match any saved or dismissed account;
        // when the credential has a real `sub`, only match legacy `email:`-keyed records so `email:`
        // entries do not duplicate while distinct Google `sub`s sharing an email remain separate.
        const auto emailMatchesId = [hasSubject](const std::wstring& id) {
            return !hasSubject || id.starts_with(L"email:");
        };
        if (!liveEmail.empty())
        {
            for (const auto& [id, account] : data.Accounts)
            {
                if (emailMatchesId(id) && SameText(account.Email, liveEmail))
                {
                    return make(id, account.Email);
                }
            }
            for (const auto& [id, email] : data.DismissedEmails)
            {
                if (emailMatchesId(id) && SameText(email, liveEmail))
                {
                    return make(id, email);
                }
            }
        }
        if (hasSubject)
        {
            auto claims = *credential.Claims;
            if (claims.Email.empty())
            {
                claims.Email = liveEmail;
            }
            return claims;
        }
        if (!liveEmail.empty())
        {
            IdentityClaims claims;
            claims.Subject = EmailAccountId(liveEmail);
            claims.Email = liveEmail;
            return claims;
        }
        return std::nullopt;
    }

    AbsorbResult Absorb(StoreData& data, const Credential& credential, bool importDismissed)
    {
        const auto identity = Identify(data, credential);
        if (!identity || identity->Subject.empty())
        {
            return {};
        }
        const auto& id = identity->Subject;
        if (auto it = data.Accounts.find(id); it != data.Accounts.end())
        {
            auto& account = it->second;
            bool changed = false;
            if (account.CredentialJson != credential.Json)
            {
                account.CredentialJson = credential.Json;
                account.RequiresReauth = false;
                changed = true;
            }
            changed |= Fill(account.Email, identity->Email);
            changed |= Fill(account.Name, identity->Name);
            changed |= Fill(account.Picture, identity->Picture);
            return { changed, id };
        }

        const bool dismissed = std::any_of(data.Dismissed.begin(), data.Dismissed.end(), [&id](const std::wstring& value) {
            return SameText(value, id);
        });
        if (dismissed && !importDismissed)
        {
            bool changed = false;
            if (!identity->Email.empty())
            {
                auto& stored = data.DismissedEmails[id];
                if (!SameText(stored, identity->Email))
                {
                    stored = identity->Email;
                    changed = true;
                }
            }
            return { changed, std::nullopt };
        }

        std::erase_if(data.Dismissed, [&id](const std::wstring& value) { return SameText(value, id); });
        data.DismissedEmails.erase(id);
        AccountRecord record;
        record.Id = id;
        record.Email = identity->Email;
        record.Name = identity->Name;
        record.Picture = identity->Picture;
        record.CredentialJson = credential.Json;
        record.AuthenticatedAt = NowSeconds();
        data.Accounts.emplace(id, std::move(record));
        return { true, id };
    }

    AccountManager::AccountManager(std::filesystem::path storePath, std::shared_ptr<LoginStore> login,
                                   AgyPaths paths, std::function<QuotaSnapshot()> queryQuota) :
        _storePath{ std::filesystem::absolute(std::move(storePath)) },
        _login{ std::move(login) },
        _paths{ std::move(paths) },
        _queryQuota{ std::move(queryQuota) }
    {
    }

    class AccountManager::LockedStore
    {
    public:
        explicit LockedStore(AccountManager& manager) :
            _thread{ manager._mutex }
        {
            std::filesystem::create_directories(manager._storePath.parent_path());
            const auto path = manager._storePath.wstring() + L".lock";
            _file.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            THROW_LAST_ERROR_IF(!_file);
            OVERLAPPED offset{};
            THROW_IF_WIN32_BOOL_FALSE(LockFileEx(_file.get(), LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset));
            // Every operation starts from the last committed snapshot. This also discards failed in-memory edits.
            manager._Load();
            if (manager._store.Pending)
            {
                const auto& pending = *manager._store.Pending;
                bool abandoned = pending.ExpiresAt <= NowMilliseconds();
                if (!abandoned && pending.OwnerPid != GetCurrentProcessId())
                {
                    wil::unique_handle owner{ OpenProcess(SYNCHRONIZE, FALSE, pending.OwnerPid) };
                    abandoned = owner ? WaitForSingleObject(owner.get(), 0) == WAIT_OBJECT_0 : GetLastError() == ERROR_INVALID_PARAMETER;
                }
                if (abandoned)
                {
                    manager._CancelPending();
                }
            }
        }

    private:
        std::unique_lock<std::mutex> _thread;
        wil::unique_hfile _file; // Closing releases the byte-range lock, including on process exit.
    };

    static std::optional<QuotaSnapshot> ReadQuota(const JsonObject& entry)
    {
        const auto saved = GetObject(entry, L"last_quota");
        if (!saved)
        {
            return std::nullopt;
        }
        QuotaSnapshot quota;
        if (const auto queriedAt = GetNumber(saved, L"queried_at"))
        {
            quota.QueriedAt = static_cast<int64_t>(*queriedAt);
        }
        if (const auto tiers = GetArray(saved, L"tiers"))
        {
            for (const auto& value : tiers)
            {
                if (value.ValueType() != JsonValueType::Object)
                {
                    continue;
                }
                const auto tier = value.GetObject();
                const auto id = GetString(tier, L"id");
                const auto remaining = GetNumber(tier, L"remaining");
                if (id && remaining && std::ranges::find(QuotaTierIds, *id) != QuotaTierIds.end())
                {
                    quota.Tiers.push_back({ *id, std::clamp(*remaining, 0.0, 1.0),
                                            GetString(tier, L"reset").value_or(std::wstring{}) });
                }
            }
        }
        return quota.Tiers.empty() ? std::nullopt : std::optional{ std::move(quota) };
    }

    static StoreData DecodeStore(const std::filesystem::path& path, int& version)
    {
        // Let OS/filesystem read failures propagate without quarantining the store.
        const auto bytes = ReadFileBytes(path);
        const auto plain = Unprotect(bytes);
        JsonObject root{ nullptr };
        if (!JsonObject::TryParse(winrt::to_hstring(plain), root) || !root)
        {
            throw CorruptStoreError("Antigravity account store is not valid JSON");
        }
        version = static_cast<int>(GetNumber(root, L"version").value_or(1.0));
        if (version != 1 && version != 2)
        {
            throw CorruptStoreError("Unsupported Antigravity account store version");
        }
        StoreData store;
        if (const auto accounts = GetArray(root, L"accounts"))
        {
            for (uint32_t i = 0; i < accounts.Size(); ++i)
            {
                const auto value = accounts.GetAt(i);
                if (value.ValueType() != JsonValueType::Object)
                {
                    continue;
                }
                const auto object = value.GetObject();
                const auto id = GetString(object, L"sub");
                if (!id || id->empty())
                {
                    continue;
                }
                std::optional<std::wstring> credentialJson;
                if (const auto credentialObject = GetObject(object, L"credential"))
                {
                    credentialJson = Stringify(credentialObject);
                }
                if (!credentialJson || !ParseCredential(*credentialJson))
                {
                    continue;
                }
                AccountRecord record;
                record.Id = *id;
                if (auto email = GetString(object, L"email"))
                {
                    record.Email = std::move(*email);
                }
                if (auto name = GetString(object, L"name"))
                {
                    record.Name = std::move(*name);
                }
                if (auto picture = GetString(object, L"picture"))
                {
                    record.Picture = std::move(*picture);
                }
                record.CredentialJson = std::move(*credentialJson);
                if (auto authenticatedAt = GetNumber(object, L"authenticated_at"))
                {
                    record.AuthenticatedAt = static_cast<int64_t>(*authenticatedAt);
                }
                if (auto requiresReauth = GetBoolean(object, L"requires_reauth"))
                {
                    record.RequiresReauth = *requiresReauth;
                }
                record.LastQuota = ReadQuota(object);
                store.Accounts.emplace(record.Id, std::move(record));
            }
        }
        if (const auto dismissed = GetArray(root, L"dismissed"))
        {
            for (uint32_t i = 0; i < dismissed.Size(); ++i)
            {
                const auto value = dismissed.GetAt(i);
                if (value.ValueType() != JsonValueType::String)
                {
                    continue;
                }
                const auto id = value.GetString();
                store.Dismissed.emplace_back(id.c_str(), id.size());
            }
        }
        if (const auto entries = GetArray(root, L"dismissed_emails"))
        {
            for (uint32_t i = 0; i < entries.Size(); ++i)
            {
                const auto value = entries.GetAt(i);
                if (value.ValueType() != JsonValueType::Object)
                {
                    continue;
                }
                const auto object = value.GetObject();
                auto id = GetString(object, L"id");
                auto email = GetString(object, L"email");
                if (id && email && !id->empty())
                {
                    store.DismissedEmails[*id] = *email;
                }
            }
        }

        store.IncompleteTarget = GetString(root, L"incomplete_target").value_or(std::wstring{});
        store.LoginGeneration = static_cast<uint64_t>(std::max(0.0, GetNumber(root, L"login_generation").value_or(0.0)));
        if (const auto pending = GetObject(root, L"pending_login"))
        {
            const auto id = GetString(pending, L"id");
            const auto expiresAt = GetNumber(pending, L"expires_at");
            if (id && !id->empty() && expiresAt)
            {
                store.Pending = PendingLogin{ *id,
                                              GetString(pending, L"expected").value_or(std::wstring{}),
                                              GetString(pending, L"restore").value_or(std::wstring{}),
                                              static_cast<uint32_t>(std::max(0.0, GetNumber(pending, L"owner").value_or(0.0))),
                                              static_cast<int64_t>(*expiresAt) };
            }
        }
        return store;
    }

    void AccountManager::_SetAsideCorruptStore() noexcept
    {
        try
        {
            const auto base = _storePath.wstring() + L".corrupt-" + std::to_wstring(NowSeconds());
            auto target = base;
            if (std::filesystem::exists(target))
            {
                target = base + L"-" + NewId();
            }
            MoveFileExW(_storePath.c_str(), target.c_str(), 0);
        }
        catch (...)
        {
        }
    }

    void AccountManager::_Load()
    {
        int version = 1;
        if (std::filesystem::exists(_storePath))
        {
            try
            {
                _store = DecodeStore(_storePath, version);
            }
            catch (const CorruptStoreError&)
            {
                // Keep the unreadable file aside without overwriting it (matching CC Switch).
                _SetAsideCorruptStore();
                _store = {};
                version = 1;
            }
        }
        else
        {
            _store = {};
        }
        if (_checkedBackups || version >= 2)
        {
            return;
        }
        // Older builds quarantined valid v1 files when their optional dismissal lists were absent.
        // Merge only missing records, newest first. A newer deletion always wins.
        const auto prefix = _storePath.filename().wstring() + L".bad-";
        std::vector<std::pair<uint64_t, std::filesystem::path>> backups;
        for (const auto& file : std::filesystem::directory_iterator{ _storePath.parent_path() })
        {
            const auto name = file.path().filename().wstring();
            if (name.starts_with(prefix) && name.size() > prefix.size() &&
                name.find_first_not_of(L"0123456789", prefix.size()) == std::wstring::npos && file.is_regular_file())
            {
                uint64_t timestamp = 0;
                try
                {
                    timestamp = std::stoull(name.substr(prefix.size()));
                }
                catch (...)
                {
                    continue;
                }
                backups.emplace_back(timestamp, file.path());
            }
        }
        std::ranges::sort(backups, [](const auto& left, const auto& right) {
            return left.first != right.first ? left.first > right.first : left.second > right.second;
        });
        bool recovered = false;
        for (const auto& [timestamp, path] : backups)
        {
            StoreData saved;
            int backupVersion = 1;
            try
            {
                saved = DecodeStore(path, backupVersion);
            }
            catch (...)
            {
                continue; // Leave genuinely unreadable backups in place.
            }
            const auto missing = [&](const std::wstring& id) {
                return !_store.Accounts.contains(id) &&
                       std::ranges::none_of(_store.Dismissed, [&](const std::wstring& value) { return SameText(value, id); });
            };
            for (const auto& id : saved.Dismissed)
            {
                if (missing(id))
                {
                    _store.Dismissed.emplace_back(id);
                    if (const auto it = saved.DismissedEmails.find(id); it != saved.DismissedEmails.end())
                    {
                        _store.DismissedEmails.emplace(*it);
                    }
                }
            }
            for (auto& [id, record] : saved.Accounts)
            {
                if (missing(id))
                {
                    _store.Accounts.emplace(id, std::move(record));
                }
            }
            recovered = true;
        }
        if (recovered)
        {
            _Save();
        }
        _checkedBackups = true;
    }

    void AccountManager::_Save()
    {
        JsonObject root;
        root.Insert(L"version", JsonValue::CreateNumberValue(2));
        root.Insert(L"login_generation", JsonValue::CreateNumberValue(static_cast<double>(_store.LoginGeneration)));
        if (!_store.IncompleteTarget.empty())
        {
            root.Insert(L"incomplete_target", JsonValue::CreateStringValue(_store.IncompleteTarget));
        }
        if (_store.Pending)
        {
            const auto& pending = *_store.Pending;
            JsonObject item;
            item.Insert(L"id", JsonValue::CreateStringValue(pending.Id));
            item.Insert(L"expected", JsonValue::CreateStringValue(pending.ExpectedAccount));
            item.Insert(L"restore", JsonValue::CreateStringValue(pending.RestoreRaw));
            item.Insert(L"owner", JsonValue::CreateNumberValue(pending.OwnerPid));
            item.Insert(L"expires_at", JsonValue::CreateNumberValue(static_cast<double>(pending.ExpiresAt)));
            root.Insert(L"pending_login", item);
        }
        JsonArray accounts;
        for (const auto& [id, account] : _store.Accounts)
        {
            JsonObject object{ nullptr };
            if (!JsonObject::TryParse(winrt::hstring{ account.CredentialJson }, object) || !object)
            {
                throw std::runtime_error("A saved Antigravity login is not valid JSON");
            }
            JsonObject entry;
            entry.Insert(L"sub", JsonValue::CreateStringValue(winrt::hstring{ id }));
            if (!account.Email.empty())
            {
                entry.Insert(L"email", JsonValue::CreateStringValue(winrt::hstring{ account.Email }));
            }
            if (!account.Name.empty())
            {
                entry.Insert(L"name", JsonValue::CreateStringValue(winrt::hstring{ account.Name }));
            }
            if (!account.Picture.empty())
            {
                entry.Insert(L"picture", JsonValue::CreateStringValue(winrt::hstring{ account.Picture }));
            }
            entry.Insert(L"credential", object);
            entry.Insert(L"authenticated_at", JsonValue::CreateNumberValue(static_cast<double>(account.AuthenticatedAt)));
            entry.Insert(L"requires_reauth", JsonValue::CreateBooleanValue(account.RequiresReauth));
            if (account.LastQuota)
            {
                JsonObject quota;
                quota.Insert(L"queried_at", JsonValue::CreateNumberValue(static_cast<double>(account.LastQuota->QueriedAt)));
                JsonArray tiers;
                for (const auto& tier : account.LastQuota->Tiers)
                {
                    JsonObject item;
                    item.Insert(L"id", JsonValue::CreateStringValue(tier.Id));
                    item.Insert(L"remaining", JsonValue::CreateNumberValue(tier.RemainingFraction));
                    item.Insert(L"reset", JsonValue::CreateStringValue(tier.ResetTime));
                    tiers.Append(item);
                }
                quota.Insert(L"tiers", tiers);
                entry.Insert(L"last_quota", quota);
            }
            accounts.Append(entry);
        }
        root.Insert(L"accounts", accounts);

        if (!_store.Dismissed.empty())
        {
            JsonArray dismissed;
            for (const auto& id : _store.Dismissed)
            {
                dismissed.Append(JsonValue::CreateStringValue(winrt::hstring{ id }));
            }
            root.Insert(L"dismissed", dismissed);
        }
        if (!_store.DismissedEmails.empty())
        {
            JsonArray emails;
            for (const auto& [id, email] : _store.DismissedEmails)
            {
                JsonObject entry;
                entry.Insert(L"id", JsonValue::CreateStringValue(winrt::hstring{ id }));
                entry.Insert(L"email", JsonValue::CreateStringValue(winrt::hstring{ email }));
                emails.Append(entry);
            }
            root.Insert(L"dismissed_emails", emails);
        }

        const auto json = Stringify(root);
        const auto bytes = winrt::to_string(winrt::hstring{ json });
        const auto protectedBytes = Protect(bytes);
        WriteFileAtomic(_storePath, protectedBytes);
    }

    void AccountManager::_Stash(std::wstring_view raw)
    {
        JsonObject stash;
        stash.Insert(L"raw", JsonValue::CreateStringValue(winrt::hstring{ raw }));
        stash.Insert(L"saved_at", JsonValue::CreateNumberValue(static_cast<double>(NowMilliseconds())));
        const auto json = Stringify(stash);
        const auto bytes = winrt::to_string(winrt::hstring{ json });
        WriteFileAtomic(_storePath.parent_path() / L"agy-login-stash.json", Protect(bytes));
    }

    AccountManager::LiveLogin AccountManager::_ReadLive()
    {
        const auto raw = _login->Read();
        if (!raw)
        {
            return {};
        }
        if (const auto decoded = DecodeCredentialObject(*raw); decoded && IsLoggedOutMetadata(*decoded))
        {
            return {};
        }
        LiveLogin live;
        live.Raw = *raw;
        auto credential = ParseCredential(*raw);
        if (!credential || !Identify(_store, *credential))
        {
            live.Kind = LiveKind::Unrecognized;
            return live;
        }
        live.Kind = LiveKind::Known;
        live.Value = std::move(*credential);
        return live;
    }

    std::optional<std::wstring> AccountManager::_AbsorbLive(const LiveLogin& live, bool importDismissed)
    {
        if (live.Kind != LiveKind::Known)
        {
            return std::nullopt;
        }
        const auto result = Absorb(_store, live.Value, importDismissed);
        if (result.Changed)
        {
            _Save();
        }
        return result.Current;
    }

    AccountList AccountManager::_Snapshot(const std::optional<std::wstring>& current) const
    {
        AccountList result;
        result.Current = current;
        result.SwitchIncomplete = !_store.IncompleteTarget.empty();

        std::vector<const AccountRecord*> ordered;
        ordered.reserve(_store.Accounts.size());
        for (const auto& [id, account] : _store.Accounts)
        {
            ordered.push_back(&account);
        }
        std::stable_sort(ordered.begin(), ordered.end(), [](const AccountRecord* left, const AccountRecord* right) {
            if (left->AuthenticatedAt != right->AuthenticatedAt)
            {
                return left->AuthenticatedAt < right->AuthenticatedAt;
            }
            return left->Id < right->Id;
        });
        for (const auto* account : ordered)
        {
            Account entry;
            entry.Id = account->Id;
            if (!account->Email.empty())
            {
                entry.Label = account->Email;
                if (!account->Name.empty() && !SameText(account->Email, account->Name))
                {
                    entry.SecondaryLabel = account->Name;
                }
            }
            else if (!account->Name.empty())
            {
                entry.Label = account->Name;
            }
            else
            {
                entry.Label = L"Google (" + account->Id.substr(0, std::min<size_t>(6, account->Id.size())) + L")";
            }
            entry.NeedsSignIn = account->RequiresReauth;
            entry.LastQuota = account->LastQuota;
            result.Accounts.push_back(std::move(entry));
        }
        return result;
    }

    AccountList AccountManager::List()
    {
        LockedStore lock{ *this };
        LiveLogin live;
        try
        {
            live = _ReadLive();
        }
        catch (...)
        {
            return _Snapshot(std::nullopt);
        }
        return _Snapshot(_AbsorbLive(live, false));
    }

    AccountManager::~AccountManager()
    {
        // Never acquire locks or invoke WinRT/DPAPI/CredMan during DLL_PROCESS_DETACH loader lock.
        if (!_ownedLogin.empty() && !ProcessShutdownInProgress())
        {
            try
            {
                CancelLogin(_ownedLogin);
            }
            CATCH_LOG()
        }
    }

    void AccountManager::_CancelPending()
    {
        if (!_store.Pending)
        {
            return;
        }
        const auto& pending = *_store.Pending;
        if (!pending.RestoreRaw.empty() && !_login->Read())
        {
            _login->Write(pending.RestoreRaw);
        }
        _store.Pending.reset();
        _Save();
        _ownedLogin.clear();
    }

    std::wstring AccountManager::StartLogin(std::wstring_view expectedAccount)
    {
        std::wstring flowId;
        {
            LockedStore lock{ *this };
            if (!expectedAccount.empty() && !_store.Accounts.contains(std::wstring{ expectedAccount }))
            {
                throw std::runtime_error("Account to sign in again is no longer saved");
            }
            // A second flow takes over the original backup if the credential is still empty.
            const auto live = _ReadLive();
            PendingLogin pending;
            pending.Id = NewId();
            pending.ExpectedAccount = expectedAccount;
            pending.OwnerPid = GetCurrentProcessId();
            pending.ExpiresAt = NowMilliseconds() + 10 * 60 * 1000;
            pending.RestoreRaw = live.Kind == LiveKind::None && _store.Pending ? _store.Pending->RestoreRaw : live.Raw;
            if (live.Kind == LiveKind::Unrecognized)
            {
                _Stash(live.Raw);
            }
            if (live.Kind == LiveKind::Known)
            {
                Absorb(_store, live.Value, true);
            }
            _store.Pending = pending;
            ++_store.LoginGeneration;
            _Save(); // The full original value is durable before agy is signed out.
            _ownedLogin = pending.Id;
            if (live.Kind != LiveKind::None)
            {
                try
                {
                    _login->Clear();
                }
                catch (...)
                {
                    _CancelPending();
                    throw;
                }
            }
            flowId = std::move(pending.Id);
        }
        _NotifyChanged();
        return flowId;
    }

    LoginStatus AccountManager::PollLogin(std::wstring_view flow)
    {
        auto status = LoginStatus::Waiting;
        {
            LockedStore lock{ *this };
            if (!_store.Pending || _store.Pending->Id != flow)
            {
                return LoginStatus::Ended;
            }
            const auto pending = *_store.Pending;
            LiveLogin live;
            try
            {
                live = _ReadLive();
            }
            catch (...)
            {
                // Transient keychain read errors while polling should keep waiting (matching CC Switch).
                return LoginStatus::Waiting;
            }
            if (live.Kind != LiveKind::Known)
            {
                return LoginStatus::Waiting;
            }
            // A running old agy session can write its renewed access token after the clear.
            // An explicit reauthentication may legitimately return the same refresh token.
            if (pending.ExpectedAccount.empty())
            {
                const auto previous = ParseCredential(pending.RestoreRaw);
                if (previous && previous->RefreshToken == live.Value.RefreshToken)
                {
                    return LoginStatus::Waiting;
                }
            }
            const auto result = Absorb(_store, live.Value, true);
            if (!result.Current)
            {
                return LoginStatus::Waiting;
            }
            const auto wrongAccount = !pending.ExpectedAccount.empty() && pending.ExpectedAccount != *result.Current;
            const bool dirty = result.Changed || _store.IncompleteTarget != *result.Current;
            _store.IncompleteTarget = *result.Current;
            if (dirty)
            {
                // Persist the new account and IncompleteTarget while keeping Pending on disk so
                // a desktop sync failure remains retryable (matching CC Switch).
                _Save();
            }
            _FinishSwitch(live.Value.Json);
            status = wrongAccount ? LoginStatus::WrongAccount : LoginStatus::Added;
        }
        _NotifyChanged();
        return status;
    }

    void AccountManager::CancelLogin(std::wstring_view flow)
    {
        bool cancelled = false;
        {
            LockedStore lock{ *this };
            if (_store.Pending && _store.Pending->Id == flow)
            {
                _CancelPending();
                cancelled = true;
            }
        }
        if (cancelled)
        {
            _NotifyChanged();
        }
    }

    void AccountManager::_FinishSwitch(const std::wstring& credential)
    {
        if (_store.IncompleteTarget.empty())
        {
            if (_store.Pending)
            {
                _store.Pending.reset();
                _Save();
                _ownedLogin.clear();
            }
            return;
        }
        if (!_paths.StandaloneToken.empty())
        {
            // Do not treat permission errors as missing; never create the file for a CLI-only install.
            const auto attributes = GetFileAttributesW(_paths.StandaloneToken.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES)
            {
                const auto error = GetLastError();
                THROW_WIN32_IF(error, error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND);
            }
            else
            {
                WriteFileAtomic(_paths.StandaloneToken, winrt::to_string(winrt::hstring{ credential }), true);
            }
        }
        if (!_paths.DesktopScope.empty())
        {
            // DeleteFile refuses directories; a genuine I/O error leaves the switch retryable.
            if (!DeleteFileW(_paths.DesktopScope.c_str()))
            {
                const auto error = GetLastError();
                THROW_WIN32_IF(error, error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND);
            }
        }
        _store.IncompleteTarget.clear();
        _store.Pending.reset();
        _Save();
        _ownedLogin.clear();
    }

    bool AccountManager::_GatewayEnabled() const noexcept
    {
        try
        {
            if (_paths.GatewayConfig.empty())
            {
                return false;
            }
            const auto bytes = TryReadSharedFileBytes(_paths.GatewayConfig);
            if (!bytes)
            {
                return false;
            }
            JsonObject config{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(*bytes), config) || !config)
            {
                return false;
            }
            const auto gateway = GetObject(config, L"gateway");
            return gateway && GetBoolean(gateway, L"enabled").value_or(false);
        }
        catch (...)
        {
            return false;
        }
    }

    QuotaStatus AccountManager::RefreshQuota(std::wstring_view id)
    {
        // Serialize overlapping requests, without blocking switching while the CLI runs.
        std::lock_guard queryLock{ _quotaMutex };
        uint64_t generation{};
        std::wstring fingerprint;
        const std::wstring accountId{ id };
        {
            LockedStore lock{ *this };
            const auto live = _ReadLive();
            const auto current = _AbsorbLive(live, false);
            if (_store.Pending || !current || *current != id || _GatewayEnabled())
            {
                return QuotaStatus::SnapshotOnly;
            }
            const auto& cached = _store.Accounts.at(accountId).LastQuota;
            const auto age = cached ? NowMilliseconds() - cached->QueriedAt : -1;
            if (age >= 0 && age < 20000)
            {
                return QuotaStatus::Updated;
            }
            if (_lastQuotaFailureId == id &&
                _lastQuotaFailureGeneration == _store.LoginGeneration &&
                _lastQuotaFailureToken == live.Value.RefreshToken &&
                std::chrono::steady_clock::now() - _lastQuotaFailure < std::chrono::seconds{ 20 })
            {
                return QuotaStatus::Failed;
            }
            generation = _store.LoginGeneration;
            fingerprint = live.Value.RefreshToken;
        }
        if (!_queryQuota)
        {
            return QuotaStatus::Failed;
        }
        QuotaSnapshot snapshot;
        try
        {
            snapshot = _queryQuota();
        }
        catch (...)
        {
            _lastQuotaFailureId = accountId;
            _lastQuotaFailureGeneration = generation;
            _lastQuotaFailureToken = fingerprint;
            _lastQuotaFailure = std::chrono::steady_clock::now();
            return QuotaStatus::Failed;
        }
        bool savedQuota = false;
        {
            LockedStore lock{ *this };
            const auto live = _ReadLive();
            const auto it = _store.Accounts.find(accountId);
            if (it == _store.Accounts.end() || live.Kind != LiveKind::Known || live.Value.RefreshToken != fingerprint ||
                _store.LoginGeneration != generation || _GatewayEnabled())
            {
                return QuotaStatus::SnapshotOnly;
            }
            if (!it->second.LastQuota || it->second.LastQuota->QueriedAt <= snapshot.QueriedAt)
            {
                it->second.LastQuota = std::move(snapshot);
                _Save();
                savedQuota = true;
            }
            _lastQuotaFailureId.clear();
            _lastQuotaFailureGeneration = 0;
            _lastQuotaFailureToken.clear();
        }
        if (savedQuota)
        {
            _NotifyChanged();
        }
        return QuotaStatus::Updated;
    }

    void AccountManager::RemoveAccount(std::wstring_view id)
    {
        {
            LockedStore lock{ *this };
            const auto it = _store.Accounts.find(std::wstring{ id });
            if (it == _store.Accounts.end())
            {
                throw std::runtime_error("The Antigravity account is no longer saved");
            }
            if (std::none_of(_store.Dismissed.begin(), _store.Dismissed.end(), [id](const std::wstring& value) {
                    return SameText(value, id);
                }))
            {
                _store.Dismissed.emplace_back(id);
            }
            if (!it->second.Email.empty())
            {
                _store.DismissedEmails[it->second.Id] = it->second.Email;
            }
            _store.Accounts.erase(it);
            _Save();
        }
        _NotifyChanged();
    }

    AccountProvider::ChangeSubscription AccountManager::Subscribe(ChangeCallback callback)
    {
        if (!callback)
        {
            return {};
        }
        const auto registry = _listeners;
        uint64_t id{};
        {
            std::lock_guard lock{ registry->Mutex };
            id = registry->NextId++;
            registry->Callbacks.emplace(id, std::move(callback));
        }
        return { std::shared_ptr<int>(new int{}, [registry, id](int* sentinel) noexcept {
            delete sentinel;
            try
            {
                std::lock_guard lock{ registry->Mutex };
                registry->Callbacks.erase(id);
            }
            catch (...)
            {
            }
        }) };
    }

    void AccountManager::_NotifyChanged() noexcept
    {
        if (ProcessShutdownInProgress())
        {
            return;
        }
        std::vector<ChangeCallback> callbacks;
        try
        {
            std::lock_guard lock{ _listeners->Mutex };
            callbacks.reserve(_listeners->Callbacks.size());
            for (const auto& [id, cb] : _listeners->Callbacks)
            {
                callbacks.push_back(cb);
            }
        }
        catch (...)
        {
            return;
        }
        for (const auto& cb : callbacks)
        {
            try
            {
                cb();
            }
            catch (...)
            {
            }
        }
    }

    class AccountManager::SwitchOperation final : public SwitchTransaction
    {
    public:
        explicit SwitchOperation(AccountManager& manager) :
            _manager{ manager }
        {
            _lock.emplace(manager);
        }

        ~SwitchOperation() override
        {
            // Release the store lock before notifying listeners so subscribers can call List() safely.
            _lock.reset();
            if (_changed)
            {
                _manager._NotifyChanged();
            }
        }

        Availability FindTarget(std::wstring_view id) override
        {
            const auto it = _manager._store.Accounts.find(std::wstring{ id });
            if (it == _manager._store.Accounts.end())
            {
                return Availability::Missing;
            }
            return it->second.RequiresReauth ? Availability::NeedsSignIn : Availability::Available;
        }

        std::optional<std::wstring> PreserveCurrent() override
        {
            // Keep any pending login intact until switching succeeds (matching CC Switch switch_to).
            const auto live = _manager._ReadLive();
            _verifiedCredential = live.Value.Json;
            if (live.Kind == LiveKind::Unrecognized)
            {
                _manager._Stash(live.Raw);
            }
            return _manager._AbsorbLive(live, true);
        }

        void Activate(std::wstring_view id) override
        {
            const auto it = _manager._store.Accounts.find(std::wstring{ id });
            if (it == _manager._store.Accounts.end())
            {
                throw std::runtime_error("The Antigravity account is no longer saved");
            }
            auto encoded = EncodeLoginForWindows(it->second.CredentialJson);
            _expectedRefreshToken = std::move(encoded.RefreshToken);
            const auto previousIncomplete = _manager._store.IncompleteTarget;
            _manager._store.IncompleteTarget = id;
            ++_manager._store.LoginGeneration;
            _manager._Save();
            try
            {
                _manager._login->Write(encoded.Json);
                _changed = true;
            }
            catch (...)
            {
                if (previousIncomplete.empty())
                {
                    try
                    {
                        _manager._store.IncompleteTarget.clear();
                        _manager._Save();
                    }
                    catch (...)
                    {
                    }
                }
                throw;
            }
        }

        bool ConfirmActivation() noexcept override
        {
            try
            {
                const auto raw = _manager._login->Read();
                if (!raw)
                {
                    return false;
                }
                const auto credential = ParseCredential(*raw);
                if (credential && !_expectedRefreshToken.empty() && credential->RefreshToken == _expectedRefreshToken)
                {
                    _verifiedCredential = credential->Json;
                    return true;
                }
                return false;
            }
            catch (...)
            {
                return false;
            }
        }

        void FinishActivation(std::wstring_view) override
        {
            _manager._FinishSwitch(_verifiedCredential);
            _changed = true;
        }

    private:
        AccountManager& _manager;
        std::optional<LockedStore> _lock;
        std::wstring _verifiedCredential;
        std::wstring _expectedRefreshToken;
        bool _changed{ false };
    };

    std::unique_ptr<SwitchTransaction> AccountManager::BeginSwitch()
    {
        return std::make_unique<SwitchOperation>(*this);
    }

    std::shared_ptr<AccountProvider> SharedAccountProvider()
    {
        static const std::shared_ptr<AccountProvider> provider = []() -> std::shared_ptr<AccountProvider> {
            try
            {
                wil::unique_cotaskmem_string localAppData;
                THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &localAppData));
                const std::filesystem::path directory = std::filesystem::path{ localAppData.get() } / L"Winmux";
                std::error_code ec;
                std::filesystem::create_directories(directory, ec);
                if (ec)
                {
                    return nullptr;
                }
                wil::unique_cotaskmem_string profile, roaming;
                THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile));
                THROW_IF_FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming));
                const auto gemini = std::filesystem::path{ profile.get() } / L".gemini";
                AgyPaths paths{ gemini / L"jetski-standalone-oauth-token",
                                std::filesystem::path{ roaming.get() } / L"Antigravity" / L"credential-user-scope",
                                gemini / L"config" / L"config.json" };
                return std::make_shared<AccountManager>(directory / L"agy-accounts.json", MakeWindowsCredentialStore(), std::move(paths), QueryAgyQuota);
            }
            catch (...)
            {
                return nullptr;
            }
        }();
        return provider;
    }
}
