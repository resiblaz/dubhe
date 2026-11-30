// Licensed under the MIT license.

#include "pch.h"
#include "AgyAccountStore.h"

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
            if (!object.HasKey(key))
            {
                return std::nullopt;
            }
            const auto value = object.Lookup(key);
            if (!value || value.ValueType() != JsonValueType::String)
            {
                return std::nullopt;
            }
            const auto text = value.GetString();
            return std::wstring{ text.c_str(), text.size() };
        }

        std::optional<double> GetNumber(const JsonObject& object, const wchar_t* key)
        {
            if (!object.HasKey(key))
            {
                return std::nullopt;
            }
            const auto value = object.Lookup(key);
            if (!value || value.ValueType() != JsonValueType::Number)
            {
                return std::nullopt;
            }
            return value.GetNumber();
        }

        std::optional<bool> GetBoolean(const JsonObject& object, const wchar_t* key)
        {
            if (!object.HasKey(key))
            {
                return std::nullopt;
            }
            const auto value = object.Lookup(key);
            if (!value || value.ValueType() != JsonValueType::Boolean)
            {
                return std::nullopt;
            }
            return value.GetBoolean();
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
            std::string result{ StoreMagic };
            result.append(reinterpret_cast<const char*>(output.pbData), output.cbData);
            LocalFree(output.pbData);
            return result;
        }

        std::string Unprotect(std::string_view stored)
        {
            if (stored.size() <= StoreMagic.size() || stored.substr(0, StoreMagic.size()) != StoreMagic)
            {
                throw std::runtime_error("Antigravity account store has an unknown format");
            }
            DATA_BLOB input{};
            input.cbData = static_cast<DWORD>(stored.size() - StoreMagic.size());
            input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(stored.data() + StoreMagic.size()));
            DATA_BLOB output{};
            if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
            {
                winrt::throw_last_error();
            }
            std::string result{ reinterpret_cast<const char*>(output.pbData), output.cbData };
            LocalFree(output.pbData);
            return result;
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
                throw std::runtime_error("Antigravity account store is unexpectedly large");
            }
            std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
            DWORD read = 0;
            THROW_IF_WIN32_BOOL_FALSE(ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr));
            bytes.resize(read);
            return bytes;
        }

        void WriteFileAtomic(const std::filesystem::path& path, std::string_view bytes)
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
            const auto temporary = path.wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId());
            {
                wil::unique_hfile file{ CreateFileW(temporary.c_str(),
                                                    GENERIC_WRITE,
                                                    0,
                                                    nullptr,
                                                    CREATE_ALWAYS,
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
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                const auto error = GetLastError();
                DeleteFileW(temporary.c_str());
                THROW_WIN32(error);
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
            const auto tokenValue = object.Lookup(L"token");
            if (!tokenValue || tokenValue.ValueType() != JsonValueType::Object)
            {
                return std::nullopt;
            }
            auto refresh = GetString(tokenValue.GetObject(), L"refresh_token");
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
            if (result.Claims && !result.Claims->Email.empty())
            {
                result.Email = result.Claims->Email;
            }
            else if (auto email = GetString(object, L"id_token_email"))
            {
                result.Email = Trim(*email);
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
            if (!object.HasKey(L"id_token_email") && credential->Claims && !credential->Claims->Email.empty())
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

        const auto make = [&credential](std::wstring_view id, std::wstring_view storedEmail) {
            IdentityClaims claims;
            claims.Subject = std::wstring{ id };
            claims.Email = !credential.Email.empty() ? credential.Email : std::wstring{ storedEmail };
            if (credential.Claims)
            {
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
        if (!credential.Email.empty())
        {
            for (const auto& [id, account] : data.Accounts)
            {
                if (SameText(account.Email, credential.Email))
                {
                    return make(id, account.Email);
                }
            }
            for (const auto& [id, email] : data.DismissedEmails)
            {
                if (SameText(email, credential.Email))
                {
                    return make(id, email);
                }
            }
        }
        if (credential.Claims && !credential.Claims->Subject.empty())
        {
            auto claims = *credential.Claims;
            if (claims.Email.empty())
            {
                claims.Email = credential.Email;
            }
            return claims;
        }
        if (!credential.Email.empty())
        {
            IdentityClaims claims;
            claims.Subject = EmailAccountId(credential.Email);
            claims.Email = credential.Email;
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

    AccountManager::AccountManager(std::filesystem::path storePath, std::shared_ptr<LoginStore> login) :
        _storePath{ std::move(storePath) },
        _login{ std::move(login) }
    {
        _Load();
    }

    void AccountManager::_Load()
    {
        _store = {};
        _revision = 0;
        std::error_code ec;
        if (!std::filesystem::exists(_storePath, ec) || ec)
        {
            return;
        }
        try
        {
            const auto plain = Unprotect(ReadFileBytes(_storePath));
            const auto text = winrt::to_hstring(plain);
            JsonObject root{ nullptr };
            if (!JsonObject::TryParse(text, root) || !root)
            {
                throw std::runtime_error("Antigravity account store is not JSON");
            }
            if (const auto accountsValue = root.Lookup(L"accounts"); accountsValue && accountsValue.ValueType() == JsonValueType::Array)
            {
                const auto accounts = accountsValue.GetArray();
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
                    if (const auto credentialValue = object.Lookup(L"credential");
                        credentialValue && credentialValue.ValueType() == JsonValueType::Object)
                    {
                        credentialJson = Stringify(credentialValue.GetObject());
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
                    _store.Accounts.emplace(record.Id, std::move(record));
                }
            }
            if (const auto dismissedValue = root.Lookup(L"dismissed");
                dismissedValue && dismissedValue.ValueType() == JsonValueType::Array)
            {
                const auto dismissed = dismissedValue.GetArray();
                for (uint32_t i = 0; i < dismissed.Size(); ++i)
                {
                    const auto value = dismissed.GetAt(i);
                    if (value.ValueType() != JsonValueType::String)
                    {
                        continue;
                    }
                    const auto id = value.GetString();
                    _store.Dismissed.emplace_back(id.c_str(), id.size());
                }
            }
            if (const auto emailsValue = root.Lookup(L"dismissed_emails");
                emailsValue && emailsValue.ValueType() == JsonValueType::Array)
            {
                const auto entries = emailsValue.GetArray();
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
                        _store.DismissedEmails[*id] = *email;
                    }
                }
            }
        }
        catch (...)
        {
            _store = {};
            _SetAsideStore();
        }
    }

    void AccountManager::_Save()
    {
        JsonObject root;
        root.Insert(L"version", JsonValue::CreateNumberValue(1));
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
        ++_revision;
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

    void AccountManager::_SetAsideStore() noexcept
    {
        try
        {
            std::error_code ec;
            if (!std::filesystem::exists(_storePath, ec) || ec)
            {
                return;
            }
            const auto backup = _storePath.wstring() + L".bad-" + std::to_wstring(NowSeconds());
            MoveFileExW(_storePath.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        catch (...)
        {
        }
    }

    AccountManager::LiveLogin AccountManager::_ReadLive()
    {
        const auto raw = _login->Read();
        if (!raw)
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
        result.Revision = _revision;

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
            result.Accounts.push_back(std::move(entry));
        }
        return result;
    }

    AccountList AccountManager::List()
    {
        std::lock_guard lock{ _mutex };
        std::optional<std::wstring> current;
        try
        {
            current = _AbsorbLive(_ReadLive(), false);
        }
        catch (...)
        {
            current.reset();
        }
        return _Snapshot(current);
    }

    uint64_t AccountManager::AddAccount()
    {
        std::lock_guard lock{ _mutex };
        const auto live = _ReadLive();
        if (live.Kind == LiveKind::Unrecognized)
        {
            _Stash(live.Raw);
        }
        _AbsorbLive(live, false);
        return _revision;
    }

    void AccountManager::RemoveAccount(std::wstring_view id)
    {
        std::lock_guard lock{ _mutex };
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

    class AccountManager::SwitchOperation final : public SwitchTransaction
    {
    public:
        SwitchOperation(AccountManager& manager, std::unique_lock<std::mutex>&& lock) :
            _manager{ manager },
            _lock{ std::move(lock) }
        {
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
            const auto live = _manager._ReadLive();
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
            _manager._login->Write(encoded.Json);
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
                return credential && !_expectedRefreshToken.empty() && credential->RefreshToken == _expectedRefreshToken;
            }
            catch (...)
            {
                return false;
            }
        }

    private:
        AccountManager& _manager;
        std::unique_lock<std::mutex> _lock;
        std::wstring _expectedRefreshToken;
    };

    std::unique_ptr<SwitchTransaction> AccountManager::BeginSwitch()
    {
        std::unique_lock lock{ _mutex };
        return std::make_unique<SwitchOperation>(*this, std::move(lock));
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
                return std::make_shared<AccountManager>(directory / L"agy-accounts.json", MakeWindowsCredentialStore());
            }
            catch (...)
            {
                return nullptr;
            }
        }();
        return provider;
    }
}
