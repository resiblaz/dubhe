// Licensed under the MIT license.
#include "pch.h"
#include "AgyQuota.h"
#include "CapturedProcess.h"
#include "WorkspaceAgentResume.h"
#include "WorkspaceProxyConfig.h"

#include <shlobj.h>
#include <cwctype>
#include <winrt/Windows.Data.Json.h>

using namespace winrt::Windows::Data::Json;
using namespace winrt::TerminalApp::implementation;

namespace TerminalApp::AgyAccounts
{
    namespace
    {
        std::optional<std::wstring> TryGetString(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            if (!value || value.ValueType() != JsonValueType::String)
            {
                return std::nullopt;
            }
            const auto text = value.GetString();
            return std::wstring{ text.c_str(), text.size() };
        }

        JsonObject TryGetObject(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            return value && value.ValueType() == JsonValueType::Object ? value.GetObject() : JsonObject{ nullptr };
        }

        JsonArray TryGetArray(const JsonObject& object, const wchar_t* key)
        {
            const auto value = object.TryLookup(key);
            return value && value.ValueType() == JsonValueType::Array ? value.GetArray() : JsonArray{ nullptr };
        }

        std::wstring QuotaWorkingDirectory() noexcept
        {
            try
            {
                wil::unique_cotaskmem_string profile;
                if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile)) && profile && *profile.get() != L'\0')
                {
                    return std::wstring{ profile.get() };
                }
            }
            catch (...)
            {
            }
            return {};
        }
    }

    static std::wstring OfficialCommand(const winrt::hstring& shell,
                                        bool usage,
                                        const std::map<std::wstring, std::wstring>& proxyEnvironment = {})
    {
        const auto agy = WorkspaceAgentResume::ResolveAgentCliPath(WorkspaceAgentResume::AgyProvider, false);
        if (shell.empty() || agy.empty())
        {
            return {};
        }
        std::wstring envPrefix{ LR"(set "GEMINI_API_KEY=" & set "GOOGLE_GEMINI_BASE_URL=")" };
        const auto safeEnv = WorkspaceAgentResume::SanitizeCapturedEnvironment(WorkspaceAgentResume::AgyProvider, proxyEnvironment);
        for (const auto& [key, value] : safeEnv)
        {
            if (key == L"HTTP_PROXY" || key == L"HTTPS_PROXY" || key == L"ALL_PROXY" || key == L"NO_PROXY")
            {
                envPrefix.append(fmt::format(FMT_COMPILE(LR"( & set "{}={}")"), key, value));
            }
        }
        // /s removes the enclosing /c quotes. Both paths are resolved locally.
        return fmt::format(LR"("{}" /d /v:off /s /c "{} & "{}"{}")",
                           shell, envPrefix, agy, usage ? L" --print /usage --output-format json" : L"");
    }

    std::wstring AgyLoginCommandline(const std::map<std::wstring, std::wstring>& proxyEnvironment)
    {
        return OfficialCommand(WorkspaceAgentResume::ResolveSystemCommandProcessorPath(), false, proxyEnvironment);
    }

    std::vector<QuotaTier> ParseAgyUsage(std::string_view output)
    {
        try
        {
            JsonObject root{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(output), root) || !root)
            {
                return {};
            }
            const auto status = TryGetString(root, L"status");
            if (!status || *status != L"SUCCESS")
            {
                return {};
            }
            const auto command = TryGetObject(root, L"command");
            const auto data = command ? TryGetObject(command, L"data") : JsonObject{ nullptr };
            const auto groups = data ? TryGetArray(data, L"groups") : JsonArray{ nullptr };
            std::map<std::wstring, QuotaTier> tiers;
            if (groups)
            {
                for (const auto& value : groups)
                {
                    if (value.ValueType() != JsonValueType::Object)
                    {
                        continue;
                    }
                    const auto buckets = TryGetArray(value.GetObject(), L"buckets");
                    if (!buckets)
                    {
                        continue;
                    }
                    for (const auto& item : buckets)
                    {
                        if (item.ValueType() != JsonValueType::Object)
                        {
                            continue;
                        }
                        const auto bucket = item.GetObject();
                        const auto id = TryGetString(bucket, L"id");
                        const auto fraction = bucket.TryLookup(L"remaining_fraction");
                        if (id && std::ranges::find(QuotaTierIds, *id) != QuotaTierIds.end() &&
                            fraction && fraction.ValueType() == JsonValueType::Number)
                        {
                            auto resetTime = TryGetString(bucket, L"reset_time").value_or(std::wstring{});
                            tiers[*id] = { *id, std::clamp(fraction.GetNumber(), 0.0, 1.0), std::move(resetTime) };
                        }
                    }
                }
            }
            std::vector<QuotaTier> result;
            for (const auto id : QuotaTierIds)
            {
                if (auto it = tiers.find(std::wstring{ id }); it != tiers.end())
                {
                    result.emplace_back(std::move(it->second));
                }
            }
            return result;
        }
        catch (...)
        {
            return {};
        }
    }

    QuotaSnapshot QueryAgyQuota()
    {
        const auto shell = WorkspaceAgentResume::ResolveSystemCommandProcessorPath();
        auto command = OfficialCommand(shell, true);
        if (command.empty())
        {
            throw std::runtime_error("Antigravity CLI was not found");
        }
        const auto workingDirectory = QuotaWorkingDirectory();
        const auto resolvedProxy = WorkspaceProxyConfig::ResolveForAgent(
            WorkspaceProxyConfig::ActiveSettings(),
            WorkspaceAgentResume::AgyProvider,
            std::nullopt,
            true);
        auto envBlock = WorkspaceProxyConfig::BuildProcessEnvironmentBlock(
            { L"GEMINI_API_KEY", L"GOOGLE_GEMINI_BASE_URL" },
            WorkspaceProxyConfig::ToEnvironmentMap(resolvedProxy));
        const auto output = RunCapturedProcess(shell.c_str(), std::move(command),
                                               workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
                                               envBlock.data(),
                                               std::chrono::steady_clock::now() + std::chrono::seconds{ 30 }, 256 * 1024, 64 * 1024);
        if (output.Status != CommandStatus::Completed || output.ExitCode != 0)
        {
            throw std::runtime_error("Antigravity quota query failed");
        }
        auto tiers = ParseAgyUsage(output.Stdout);
        if (tiers.empty())
        {
            throw std::runtime_error("Antigravity returned no quota");
        }
        return { std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                 std::move(tiers) };
    }

    namespace
    {
        std::wstring_view TrimView(std::wstring_view text) noexcept
        {
            while (!text.empty() && std::iswspace(text.front()))
            {
                text.remove_prefix(1);
            }
            while (!text.empty() && std::iswspace(text.back()))
            {
                text.remove_suffix(1);
            }
            return text;
        }

        bool ParseFixedDigits(std::wstring_view text, size_t offset, size_t count, int& out) noexcept
        {
            if (offset + count > text.size())
            {
                return false;
            }
            int value = 0;
            for (size_t i = 0; i < count; ++i)
            {
                const auto ch = text[offset + i];
                if (ch < L'0' || ch > L'9')
                {
                    return false;
                }
                value = value * 10 + (ch - L'0');
            }
            out = value;
            return true;
        }
    }

    std::wstring FormatCompactAccountLabel(std::wstring_view label, size_t maxChars)
    {
        auto trimmed = TrimView(label);
        if (trimmed.empty())
        {
            return {};
        }
        if (const auto at = trimmed.find(L'@'); at != std::wstring_view::npos && at > 0)
        {
            trimmed = trimmed.substr(0, at);
        }
        if (maxChars >= 2 && trimmed.size() > maxChars)
        {
            std::wstring result{ trimmed.substr(0, maxChars - 1) };
            result.push_back(L'\u2026');
            return result;
        }
        return std::wstring{ trimmed };
    }

    std::wstring AccountInitial(std::wstring_view primary, std::wstring_view secondary)
    {
        const auto pick = [](std::wstring_view text) -> std::wstring {
            for (const auto ch : TrimView(text))
            {
                if (std::iswalnum(ch))
                {
                    return std::wstring(1, static_cast<wchar_t>(std::towupper(ch)));
                }
            }
            return {};
        };
        if (auto initial = pick(secondary); !initial.empty())
        {
            return initial;
        }
        if (auto initial = pick(primary); !initial.empty())
        {
            return initial;
        }
        return L"?";
    }

    std::optional<double> AccountMinQuotaFraction(const Account& account) noexcept
    {
        if (!account.LastQuota || account.LastQuota->Tiers.empty())
        {
            return std::nullopt;
        }
        std::optional<double> minimum;
        for (const auto& tier : account.LastQuota->Tiers)
        {
            if (std::ranges::find(QuotaTierIds, tier.Id) == QuotaTierIds.end())
            {
                continue;
            }
            const auto clamped = std::clamp(tier.RemainingFraction, 0.0, 1.0);
            if (!minimum || clamped < *minimum)
            {
                minimum = clamped;
            }
        }
        return minimum;
    }

    std::optional<std::wstring> FindRecommendedSwitchTarget(const AccountList& list)
    {
        if (list.Accounts.size() < 2)
        {
            return std::nullopt;
        }

        const Account* currentAccount = nullptr;
        if (list.Current)
        {
            for (const auto& account : list.Accounts)
            {
                if (account.Id == *list.Current)
                {
                    currentAccount = &account;
                    break;
                }
            }
        }

        std::optional<double> currentMin;
        bool currentNeedsHelp = false;
        if (!currentAccount || currentAccount->NeedsSignIn)
        {
            currentNeedsHelp = true;
        }
        else
        {
            currentMin = AccountMinQuotaFraction(*currentAccount);
            currentNeedsHelp = currentMin.has_value() && *currentMin <= LowQuotaWarningThreshold;
        }
        if (!currentNeedsHelp)
        {
            return std::nullopt;
        }

        const auto averageQuota = [](const Account& account) noexcept -> double {
            if (!account.LastQuota)
            {
                return 0.0;
            }
            double sum = 0.0;
            size_t count = 0;
            for (const auto& tier : account.LastQuota->Tiers)
            {
                if (std::ranges::find(QuotaTierIds, tier.Id) != QuotaTierIds.end())
                {
                    sum += std::clamp(tier.RemainingFraction, 0.0, 1.0);
                    ++count;
                }
            }
            return count > 0 ? sum / static_cast<double>(count) : 0.0;
        };

        const double minAcceptable = currentMin ? std::max(0.25, *currentMin + 0.15) : 0.25;
        std::optional<std::wstring> bestId;
        double bestMin = -1.0;
        double bestAvg = -1.0;

        for (const auto& account : list.Accounts)
        {
            if (account.NeedsSignIn || (list.Current && account.Id == *list.Current))
            {
                continue;
            }
            const auto candidateMin = AccountMinQuotaFraction(account);
            if (!candidateMin || *candidateMin < minAcceptable)
            {
                continue;
            }
            const auto candidateAvg = averageQuota(account);
            if (!bestId || *candidateMin > bestMin + 1e-6 ||
                (std::abs(*candidateMin - bestMin) <= 1e-6 && candidateAvg > bestAvg + 1e-6))
            {
                bestId = account.Id;
                bestMin = *candidateMin;
                bestAvg = candidateAvg;
            }
        }
        return bestId;
    }

    std::optional<int64_t> ParseIso8601UtcMilliseconds(std::wstring_view iso) noexcept
    {
        const auto text = TrimView(iso);
        // Minimum: YYYY-MM-DDTHH:MM:SSZ (20 chars)
        if (text.size() < 20 || text[4] != L'-' || text[7] != L'-' ||
            (text[10] != L'T' && text[10] != L't' && text[10] != L' ') ||
            text[13] != L':' || text[16] != L':')
        {
            return std::nullopt;
        }

        int year{}, month{}, day{}, hour{}, minute{}, second{};
        if (!ParseFixedDigits(text, 0, 4, year) ||
            !ParseFixedDigits(text, 5, 2, month) ||
            !ParseFixedDigits(text, 8, 2, day) ||
            !ParseFixedDigits(text, 11, 2, hour) ||
            !ParseFixedDigits(text, 14, 2, minute) ||
            !ParseFixedDigits(text, 17, 2, second))
        {
            return std::nullopt;
        }
        if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31 ||
            hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        {
            return std::nullopt;
        }

        size_t pos = 19;
        int milliseconds = 0;
        if (pos < text.size() && text[pos] == L'.')
        {
            ++pos;
            int scale = 100;
            size_t digits = 0;
            while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9')
            {
                if (scale > 0)
                {
                    milliseconds += (text[pos] - L'0') * scale;
                    scale /= 10;
                }
                ++digits;
                ++pos;
            }
            if (digits == 0)
            {
                return std::nullopt;
            }
        }

        if (pos >= text.size())
        {
            return std::nullopt;
        }

        int64_t offsetMs = 0;
        if (text[pos] == L'Z' || text[pos] == L'z')
        {
            ++pos;
        }
        else if (text[pos] == L'+' || text[pos] == L'-')
        {
            const int sign = text[pos] == L'+' ? 1 : -1;
            ++pos;
            int tzHour{}, tzMinute{};
            if (!ParseFixedDigits(text, pos, 2, tzHour))
            {
                return std::nullopt;
            }
            pos += 2;
            if (pos < text.size() && text[pos] == L':')
            {
                ++pos;
            }
            if (!ParseFixedDigits(text, pos, 2, tzMinute))
            {
                return std::nullopt;
            }
            pos += 2;
            if (tzHour > 23 || tzMinute > 59)
            {
                return std::nullopt;
            }
            offsetMs = static_cast<int64_t>(sign) * (static_cast<int64_t>(tzHour) * 60 + tzMinute) * 60 * 1000;
        }
        else
        {
            return std::nullopt;
        }

        if (pos != text.size())
        {
            return std::nullopt;
        }

        SYSTEMTIME st{};
        st.wYear = static_cast<WORD>(year);
        st.wMonth = static_cast<WORD>(month);
        st.wDay = static_cast<WORD>(day);
        st.wHour = static_cast<WORD>(hour);
        st.wMinute = static_cast<WORD>(minute);
        st.wSecond = static_cast<WORD>(second);
        st.wMilliseconds = static_cast<WORD>(milliseconds);

        FILETIME ft{};
        if (!SystemTimeToFileTime(&st, &ft))
        {
            return std::nullopt;
        }

        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        constexpr uint64_t UnixEpoch100ns = 116444736000000000ULL;
        if (uli.QuadPart < UnixEpoch100ns)
        {
            return std::nullopt;
        }

        const auto utcMs = static_cast<int64_t>((uli.QuadPart - UnixEpoch100ns) / 10000ULL) - offsetMs;
        return utcMs;
    }

    std::optional<std::wstring> FormatQuotaResetCountdown(std::wstring_view resetTimeIso, int64_t nowMs)
    {
        const auto targetMs = ParseIso8601UtcMilliseconds(resetTimeIso);
        if (!targetMs || *targetMs <= nowMs)
        {
            return std::nullopt;
        }
        const auto remainingSeconds = (*targetMs - nowMs) / 1000;
        if (remainingSeconds < 60)
        {
            return L"<1m";
        }
        const auto totalMinutes = remainingSeconds / 60;
        if (totalMinutes < 60)
        {
            return fmt::format(L"{}m", totalMinutes);
        }
        const auto totalHours = totalMinutes / 60;
        const auto minutes = totalMinutes % 60;
        if (totalHours < 24)
        {
            return minutes == 0 ? fmt::format(L"{}h", totalHours) : fmt::format(L"{}h {}m", totalHours, minutes);
        }
        const auto days = totalHours / 24;
        const auto hours = totalHours % 24;
        return hours == 0 ? fmt::format(L"{}d", days) : fmt::format(L"{}d {}h", days, hours);
    }
}
