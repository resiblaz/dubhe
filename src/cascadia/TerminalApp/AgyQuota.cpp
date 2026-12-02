// Licensed under the MIT license.
#include "pch.h"
#include "AgyQuota.h"
#include "CapturedProcess.h"
#include "WorkspaceAgentResume.h"

#include <shlobj.h>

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

    static std::wstring OfficialCommand(const winrt::hstring& shell, bool usage)
    {
        const auto agy = WorkspaceAgentResume::ResolveAgentCliPath(WorkspaceAgentResume::AgyProvider, false);
        if (shell.empty() || agy.empty())
        {
            return {};
        }
        // /s removes the enclosing /c quotes. Both paths are resolved locally.
        return fmt::format(LR"("{}" /d /v:off /s /c "set "GEMINI_API_KEY=" & set "GOOGLE_GEMINI_BASE_URL=" & "{}"{}")",
                           shell, agy, usage ? L" --print /usage --output-format json" : L"");
    }

    std::wstring AgyLoginCommandline()
    {
        return OfficialCommand(WorkspaceAgentResume::ResolveSystemCommandProcessorPath(), false);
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
        const auto output = RunCapturedProcess(shell.c_str(), std::move(command),
                                              workingDirectory.empty() ? nullptr : workingDirectory.c_str(),
                                              nullptr,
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
}
