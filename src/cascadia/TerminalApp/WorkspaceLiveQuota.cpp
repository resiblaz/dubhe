// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceLiveQuota.h"
#include "CapturedProcess.h"
#include "WorkspaceAgentResume.h"
#include "WorkspaceProxyConfig.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <vector>
#include <wil/resource.h>
#include <winrt/Windows.Data.Json.h>

namespace winrt::TerminalApp::implementation::WorkspaceLiveQuota
{
    namespace
    {
        struct CachedQuotaSlot
        {
            std::optional<LiveQuotaResult> Value;
            std::chrono::steady_clock::time_point LastAttempt{};
            bool HasAttempted{ false };
        };

        std::mutex g_quotaCacheMutex;
        CachedQuotaSlot g_codexCache;
        CachedQuotaSlot g_claudeCache;

        int64_t nowEpochMs() noexcept
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                .count();
        }

        std::wstring toLowerAscii(const std::wstring_view text)
        {
            std::wstring out{ text };
            for (auto& ch : out)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            return out;
        }

        std::string toLowerAsciiUtf8(const std::string_view text)
        {
            std::string out{ text };
            for (auto& ch : out)
            {
                if (ch >= 'A' && ch <= 'Z')
                {
                    ch = static_cast<char>(ch - 'A' + 'a');
                }
            }
            return out;
        }

        std::wstring readJsonString(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return {};
            }
            const auto v = obj.GetNamedValue(key);
            if (v.ValueType() == JsonValueType::String)
            {
                const auto s = v.GetString();
                return std::wstring{ s.c_str(), s.size() };
            }
            return {};
        }

        winrt::Windows::Data::Json::JsonObject tryGetObject(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return nullptr;
            }
            const auto v = obj.GetNamedValue(key);
            return v.ValueType() == JsonValueType::Object ? v.GetObject() : JsonObject{ nullptr };
        }

        double readJsonNumber(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key, const double fallback = 0.0)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return fallback;
            }
            const auto v = obj.GetNamedValue(key);
            return v.ValueType() == JsonValueType::Number ? v.GetNumber() : fallback;
        }

        int64_t readJsonTimestampMs(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj || !obj.HasKey(key))
            {
                return 0;
            }
            const auto v = obj.GetNamedValue(key);
            if (v.ValueType() == JsonValueType::Number)
            {
                const double n = v.GetNumber();
                return n > 1e12 ? static_cast<int64_t>(n) : static_cast<int64_t>(n * 1000.0);
            }
            if (v.ValueType() == JsonValueType::String)
            {
                if (const auto parsed = WorkspaceUsageInspector::ParseIso8601TimestampMs(v.GetString()))
                {
                    return *parsed;
                }
            }
            return 0;
        }

        UsageRateLimitWindow parseCodexRpcWindow(const winrt::Windows::Data::Json::JsonObject& raw)
        {
            UsageRateLimitWindow w{};
            if (!raw)
            {
                return w;
            }
            bool hasPct = false;
            if (raw.HasKey(L"usedPercent"))
            {
                w.UsedPercent = std::clamp(readJsonNumber(raw, L"usedPercent", 0.0), 0.0, 100.0);
                hasPct = true;
            }
            else if (raw.HasKey(L"used_percent"))
            {
                w.UsedPercent = std::clamp(readJsonNumber(raw, L"used_percent", 0.0), 0.0, 100.0);
                hasPct = true;
            }
            if (!hasPct)
            {
                return w;
            }
            w.Valid = true;
            if (raw.HasKey(L"windowDurationMins"))
            {
                w.WindowMinutes = static_cast<uint32_t>(std::max(0.0, readJsonNumber(raw, L"windowDurationMins", 0.0)));
            }
            else if (raw.HasKey(L"window_minutes"))
            {
                w.WindowMinutes = static_cast<uint32_t>(std::max(0.0, readJsonNumber(raw, L"window_minutes", 0.0)));
            }
            w.ResetsAtMs = readJsonTimestampMs(raw, L"resetsAt");
            if (w.ResetsAtMs == 0)
            {
                w.ResetsAtMs = readJsonTimestampMs(raw, L"resets_at");
            }
            return w;
        }

        std::wstring formatCodexPlanLabel(const std::wstring_view rawPlan)
        {
            const auto lowered = toLowerAscii(rawPlan);
            if (lowered.empty())
            {
                return {};
            }
            if (lowered == L"plus")
            {
                return L"Plus";
            }
            if (lowered == L"pro")
            {
                return L"Pro";
            }
            if (lowered == L"team")
            {
                return L"Team";
            }
            if (lowered == L"enterprise")
            {
                return L"Enterprise";
            }
            if (lowered == L"free")
            {
                return L"Free";
            }
            if (lowered.find(L"api") != std::wstring::npos)
            {
                return L"API Key";
            }
            return std::wstring{ rawPlan };
        }

        std::string stripAnsiEscapes(const std::string_view input)
        {
            std::string out;
            out.reserve(input.size());
            for (size_t i = 0; i < input.size();)
            {
                if (input[i] == '\x1b')
                {
                    ++i;
                    if (i < input.size() && input[i] == '[')
                    {
                        ++i;
                        while (i < input.size() && !(input[i] >= '@' && input[i] <= '~'))
                        {
                            ++i;
                        }
                        if (i < input.size())
                        {
                            ++i;
                        }
                    }
                    else if (i < input.size() && input[i] == ']')
                    {
                        ++i;
                        while (i < input.size() && input[i] != '\x07')
                        {
                            if (input[i] == '\x1b' && i + 1 < input.size() && input[i + 1] == '\\')
                            {
                                i += 2;
                                break;
                            }
                            ++i;
                        }
                        if (i < input.size() && input[i] == '\x07')
                        {
                            ++i;
                        }
                    }
                    continue;
                }
                out.push_back(input[i++]);
            }
            return out;
        }

        // Extract `X% used` or `X% left` from a cleaned Claude `/usage` text line.
        std::optional<double> extractClaudeUsedPercent(const std::string_view line)
        {
            const auto lowered = toLowerAsciiUtf8(line);
            const auto pctPos = lowered.find('%');
            if (pctPos == std::string::npos || pctPos == 0)
            {
                return std::nullopt;
            }
            size_t start = pctPos;
            bool sawDot = false;
            while (start > 0)
            {
                const char ch = lowered[start - 1];
                if (ch >= '0' && ch <= '9')
                {
                    --start;
                }
                else if (ch == '.' && !sawDot)
                {
                    sawDot = true;
                    --start;
                }
                else
                {
                    break;
                }
            }
            if (start == pctPos)
            {
                return std::nullopt;
            }
            double val = 0.0;
            try
            {
                val = std::stod(lowered.substr(start, pctPos - start));
            }
            catch (...)
            {
                return std::nullopt;
            }
            val = std::clamp(val, 0.0, 100.0);
            const auto after = lowered.substr(pctPos + 1);
            if (after.find("left") != std::string::npos || after.find("remaining") != std::string::npos)
            {
                return std::clamp(100.0 - val, 0.0, 100.0);
            }
            if (after.find("used") != std::string::npos)
            {
                return val;
            }
            return std::nullopt;
        }

        // Run `codex app-server --stdio` via pipes (zero PTY, Job Object guaranteed cleanup).
        std::optional<LiveQuotaResult> runCodexAppServerQuery(const std::chrono::milliseconds timeout)
        {
            const auto shell = WorkspaceAgentResume::ResolveSystemCommandProcessorPath();
            const auto codex = WorkspaceAgentResume::ResolveAgentCliPath(WorkspaceAgentResume::CodexProvider, false);
            if (shell.empty() || codex.empty() || !WorkspaceAgentResume::IsSafeResolvedCliPath(codex))
            {
                return std::nullopt;
            }

            const auto resolvedProxy = WorkspaceProxyConfig::ResolveForAgent(
                WorkspaceProxyConfig::ActiveSettings(),
                WorkspaceAgentResume::CodexProvider,
                std::nullopt,
                true);
            auto envBlock = WorkspaceProxyConfig::BuildProcessEnvironmentBlock(
                {},
                WorkspaceProxyConfig::ToEnvironmentMap(resolvedProxy));

            SECURITY_ATTRIBUTES sa{
                .nLength = sizeof(SECURITY_ATTRIBUTES),
                .lpSecurityDescriptor = nullptr,
                .bInheritHandle = TRUE,
            };
            wil::unique_handle stdinRead, stdinWrite;
            wil::unique_handle stdoutRead, stdoutWrite;
            wil::unique_handle nulErr{ CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr) };
            if (!nulErr ||
                !CreatePipe(stdinRead.addressof(), stdinWrite.addressof(), &sa, 0) ||
                !CreatePipe(stdoutRead.addressof(), stdoutWrite.addressof(), &sa, 0) ||
                !SetHandleInformation(stdinWrite.get(), HANDLE_FLAG_INHERIT, 0) ||
                !SetHandleInformation(stdoutRead.get(), HANDLE_FLAG_INHERIT, 0))
            {
                return std::nullopt;
            }

            wil::unique_handle job{ CreateJobObjectW(nullptr, nullptr) };
            if (!job)
            {
                return std::nullopt;
            }
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobLimits{};
            jobLimits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jobLimits, sizeof(jobLimits)))
            {
                return std::nullopt;
            }

            STARTUPINFOEXW si{};
            si.StartupInfo.cb = sizeof(si);
            si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            si.StartupInfo.hStdInput = stdinRead.get();
            si.StartupInfo.hStdOutput = stdoutWrite.get();
            si.StartupInfo.hStdError = nulErr.get();

            SIZE_T attrSize = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
            std::vector<std::byte> attrStorage(attrSize);
            si.lpAttributeList = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
            if (attrSize == 0 || !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attrSize))
            {
                return std::nullopt;
            }
            const auto deleteAttr = wil::scope_exit([&]() noexcept {
                DeleteProcThreadAttributeList(si.lpAttributeList);
            });

            HANDLE inherited[]{ stdinRead.get(), stdoutWrite.get(), nulErr.get() };
            if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
            {
                return std::nullopt;
            }

            std::wstring cmdLine = fmt::format(LR"("{}" /d /v:off /s /c ""{}" app-server --stdio")", shell, codex);
            PROCESS_INFORMATION pi{};
            if (!CreateProcessW(shell.c_str(),
                                cmdLine.data(),
                                nullptr,
                                nullptr,
                                TRUE,
                                CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                envBlock.data(),
                                nullptr,
                                &si.StartupInfo,
                                &pi))
            {
                return std::nullopt;
            }

            wil::unique_handle proc{ pi.hProcess };
            wil::unique_handle thread{ pi.hThread };
            stdinRead.reset();
            stdoutWrite.reset();
            nulErr.reset();

            if (!AssignProcessToJobObject(job.get(), proc.get()))
            {
                TerminateProcess(proc.get(), 1);
                return std::nullopt;
            }
            if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
            {
                return std::nullopt;
            }

            static constexpr std::string_view rpcBatch =
                "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"clientInfo\":{\"name\":\"dubhe\",\"version\":\"0.1.0\"}}}\n"
                "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\"}\n"
                "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"account/read\",\"params\":{\"refreshToken\":false}}\n"
                "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"account/rateLimits/read\",\"params\":null}\n";

            DWORD written = 0;
            WriteFile(stdinWrite.get(), rpcBatch.data(), static_cast<DWORD>(rpcBatch.size()), &written, nullptr);

            const auto deadline = std::chrono::steady_clock::now() + timeout;
            std::string accumulated;
            std::string accountResp;
            std::string limitsResp;
            constexpr size_t maxBytes = 256 * 1024;
            char buf[4096];

            while (std::chrono::steady_clock::now() < deadline && accumulated.size() < maxBytes)
            {
                DWORD available = 0;
                if (!PeekNamedPipe(stdoutRead.get(), nullptr, 0, nullptr, &available, nullptr))
                {
                    break;
                }
                if (available > 0)
                {
                    DWORD toRead = std::min<DWORD>(available, static_cast<DWORD>(sizeof(buf)));
                    DWORD bytesRead = 0;
                    if (!ReadFile(stdoutRead.get(), buf, toRead, &bytesRead, nullptr) || bytesRead == 0)
                    {
                        break;
                    }
                    accumulated.append(buf, bytesRead);

                    // Scan complete lines for JSON-RPC responses id=2 and id=3
                    size_t nlPos = 0;
                    while ((nlPos = accumulated.find('\n')) != std::string::npos)
                    {
                        std::string line = accumulated.substr(0, nlPos);
                        accumulated.erase(0, nlPos + 1);
                        if (!line.empty() && line.back() == '\r')
                        {
                            line.pop_back();
                        }
                        if (line.empty() || line.find("\"method\"") != std::string::npos)
                        {
                            continue;
                        }
                        winrt::Windows::Data::Json::JsonObject obj{ nullptr };
                        if (!winrt::Windows::Data::Json::JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                        {
                            continue;
                        }
                        const auto idVal = static_cast<int64_t>(readJsonNumber(obj, L"id", -1.0));
                        if (idVal == 2)
                        {
                            accountResp = std::move(line);
                        }
                        else if (idVal == 3)
                        {
                            limitsResp = std::move(line);
                        }
                    }
                    if (!accountResp.empty() && !limitsResp.empty())
                    {
                        break;
                    }
                }
                else
                {
                    if (WaitForSingleObject(proc.get(), 25) == WAIT_OBJECT_0)
                    {
                        // Drain any remaining buffered stdout once process exits
                        DWORD rem = 0;
                        if (!PeekNamedPipe(stdoutRead.get(), nullptr, 0, nullptr, &rem, nullptr) || rem == 0)
                        {
                            break;
                        }
                    }
                }
            }

            stdinWrite.reset();
            TerminateJobObject(job.get(), 0);
            if (accountResp.empty() || limitsResp.empty())
            {
                return std::nullopt;
            }
            return ParseCodexAppServerResponses(accountResp, limitsResp, nowEpochMs());
        }
    }

    std::optional<LiveQuotaResult> ParseCodexAppServerResponses(const std::string_view accountResponseJson,
                                                                const std::string_view limitsResponseJson,
                                                                const int64_t nowMs)
    {
        using namespace winrt::Windows::Data::Json;
        JsonObject accountResp{ nullptr };
        JsonObject limitsResp{ nullptr };
        if (!JsonObject::TryParse(winrt::to_hstring(accountResponseJson), accountResp) || !accountResp ||
            !JsonObject::TryParse(winrt::to_hstring(limitsResponseJson), limitsResp) || !limitsResp)
        {
            return std::nullopt;
        }
        if (accountResp.HasKey(L"error") && accountResp.GetNamedValue(L"error").ValueType() != JsonValueType::Null)
        {
            return std::nullopt;
        }

        LiveQuotaResult result{};
        result.UpdatedAtMs = nowMs;

        std::wstring accountPlanRaw;
        if (const auto acctRes = tryGetObject(accountResp, L"result"))
        {
            if (const auto acct = tryGetObject(acctRes, L"account"))
            {
                result.AccountLabel = readJsonString(acct, L"email");
                accountPlanRaw = readJsonString(acct, L"planType");
                if (accountPlanRaw.empty())
                {
                    accountPlanRaw = readJsonString(acct, L"type");
                }
            }
        }

        if (limitsResp.HasKey(L"error") && limitsResp.GetNamedValue(L"error").ValueType() != JsonValueType::Null)
        {
            return std::nullopt;
        }

        const auto limitsRes = tryGetObject(limitsResp, L"result");
        if (!limitsRes)
        {
            return std::nullopt;
        }

        JsonObject selectedEntry{ nullptr };
        if (const auto byId = tryGetObject(limitsRes, L"rateLimitsByLimitId"))
        {
            for (const auto& pair : byId)
            {
                if (pair.Value().ValueType() != JsonValueType::Object)
                {
                    continue;
                }
                const auto idLower = toLowerAscii(pair.Key());
                if (idLower == L"codex")
                {
                    selectedEntry = pair.Value().GetObject();
                    break;
                }
                if (!selectedEntry)
                {
                    selectedEntry = pair.Value().GetObject();
                }
            }
        }
        if (!selectedEntry)
        {
            selectedEntry = tryGetObject(limitsRes, L"rateLimits");
        }
        if (!selectedEntry)
        {
            return std::nullopt;
        }

        if (accountPlanRaw.empty())
        {
            accountPlanRaw = readJsonString(selectedEntry, L"planType");
        }
        result.PlanLabel = formatCodexPlanLabel(accountPlanRaw);

        const auto wPrimary = parseCodexRpcWindow(tryGetObject(selectedEntry, L"primary"));
        const auto wSecondary = parseCodexRpcWindow(tryGetObject(selectedEntry, L"secondary"));
        if (!wPrimary.Valid && !wSecondary.Valid)
        {
            return std::nullopt;
        }

        // Normalize so PrimaryLimit = 5h window (<= 600 min) and SecondaryLimit = 7d window (> 600 min).
        auto assignWindow = [&](const UsageRateLimitWindow& w, const bool defaultPrimary) {
            if (!w.Valid)
            {
                return;
            }
            if (w.WindowMinutes > 0 && w.WindowMinutes <= 600)
            {
                result.PrimaryLimit = w;
            }
            else if (w.WindowMinutes > 600)
            {
                result.SecondaryLimit = w;
            }
            else if (defaultPrimary)
            {
                result.PrimaryLimit = w;
            }
            else
            {
                result.SecondaryLimit = w;
            }
        };
        assignWindow(wPrimary, true);
        assignWindow(wSecondary, false);

        result.Valid = result.PrimaryLimit.Valid || result.SecondaryLimit.Valid;
        return result.Valid ? std::optional<LiveQuotaResult>{ std::move(result) } : std::nullopt;
    }

    std::optional<LiveQuotaResult> ParseClaudeUsageOutput(const std::string_view rawStdoutUtf8, const int64_t nowMs)
    {
        using namespace winrt::Windows::Data::Json;
        if (rawStdoutUtf8.empty())
        {
            return std::nullopt;
        }

        std::string payload{ rawStdoutUtf8 };
        // Unwrap JSON envelope produced by `claude -p "/usage" --output-format json` when present.
        JsonObject root{ nullptr };
        if (JsonObject::TryParse(winrt::to_hstring(rawStdoutUtf8), root) && root)
        {
            if (const auto resStr = readJsonString(root, L"result"); !resStr.empty())
            {
                const int len = WideCharToMultiByte(CP_UTF8, 0, resStr.data(), static_cast<int>(resStr.size()), nullptr, 0, nullptr, nullptr);
                if (len > 0)
                {
                    payload.assign(static_cast<size_t>(len), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, resStr.data(), static_cast<int>(resStr.size()), payload.data(), len, nullptr, nullptr);
                }
            }
        }

        const auto cleaned = stripAnsiEscapes(payload);
        LiveQuotaResult result{};
        result.UpdatedAtMs = nowMs;

        enum class ActivePool
        {
            None,
            Session5h,
            Weekly7d,
            Ignore,
        };
        ActivePool pool = ActivePool::None;

        size_t pos = 0;
        while (pos < cleaned.size())
        {
            const auto nl = cleaned.find('\n', pos);
            const auto end = nl == std::string::npos ? cleaned.size() : nl;
            std::string_view line{ cleaned.data() + pos, end - pos };
            pos = nl == std::string::npos ? cleaned.size() : nl + 1;

            while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r'))
            {
                line.remove_prefix(1);
            }
            while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            {
                line.remove_suffix(1);
            }
            if (line.empty())
            {
                pool = ActivePool::None;
                continue;
            }

            const auto lower = toLowerAsciiUtf8(line);
            if (lower.find("estimated cost:") != std::string::npos)
            {
                break;
            }
            if (lower.find("extra usage") != std::string::npos)
            {
                pool = ActivePool::Ignore;
                continue;
            }
            if (lower.find("current session") != std::string::npos || lower.find("5-hour") != std::string::npos || lower.find("5h") != std::string::npos)
            {
                pool = ActivePool::Session5h;
            }
            else if (lower.find("current week") != std::string::npos || lower.find("7-day") != std::string::npos || lower.find("weekly") != std::string::npos)
            {
                // Ignore model-specific secondary weekly rows once primary all-models weekly is captured.
                if (lower.find("sonnet") != std::string::npos || lower.find("opus") != std::string::npos)
                {
                    pool = ActivePool::Ignore;
                    continue;
                }
                pool = ActivePool::Weekly7d;
            }

            if (pool == ActivePool::Session5h && !result.PrimaryLimit.Valid)
            {
                if (const auto used = extractClaudeUsedPercent(line))
                {
                    result.PrimaryLimit.Valid = true;
                    result.PrimaryLimit.UsedPercent = *used;
                    result.PrimaryLimit.WindowMinutes = 300;
                }
            }
            else if (pool == ActivePool::Weekly7d && !result.SecondaryLimit.Valid)
            {
                if (const auto used = extractClaudeUsedPercent(line))
                {
                    result.SecondaryLimit.Valid = true;
                    result.SecondaryLimit.UsedPercent = *used;
                    result.SecondaryLimit.WindowMinutes = 10080;
                }
            }
        }

        result.Valid = result.PrimaryLimit.Valid || result.SecondaryLimit.Valid;
        return result.Valid ? std::optional<LiveQuotaResult>{ std::move(result) } : std::nullopt;
    }

    std::optional<LiveQuotaResult> CachedCodexQuota()
    {
        std::scoped_lock lock{ g_quotaCacheMutex };
        return g_codexCache.Value;
    }

    std::optional<LiveQuotaResult> CachedClaudeQuota()
    {
        std::scoped_lock lock{ g_quotaCacheMutex };
        return g_claudeCache.Value;
    }

    std::optional<LiveQuotaResult> RefreshCodexLiveQuota(const bool force, const std::chrono::milliseconds timeout)
    {
        const auto nowSteady = std::chrono::steady_clock::now();
        {
            std::scoped_lock lock{ g_quotaCacheMutex };
            if (!force && g_codexCache.HasAttempted && (nowSteady - g_codexCache.LastAttempt) < DefaultFreshnessTtl)
            {
                return g_codexCache.Value;
            }
        }

        auto fetched = runCodexAppServerQuery(timeout);
        {
            std::scoped_lock lock{ g_quotaCacheMutex };
            g_codexCache.LastAttempt = std::chrono::steady_clock::now();
            g_codexCache.HasAttempted = true;
            if (fetched.has_value())
            {
                g_codexCache.Value = fetched;
            }
            return g_codexCache.Value;
        }
    }

    std::optional<LiveQuotaResult> RefreshClaudeLiveQuota(const bool isThirdPartyEndpoint,
                                                          const bool force,
                                                          const std::chrono::milliseconds timeout)
    {
        if (isThirdPartyEndpoint)
        {
            return std::nullopt;
        }

        const auto nowSteady = std::chrono::steady_clock::now();
        {
            std::scoped_lock lock{ g_quotaCacheMutex };
            if (!force && g_claudeCache.HasAttempted && (nowSteady - g_claudeCache.LastAttempt) < DefaultFreshnessTtl)
            {
                return g_claudeCache.Value;
            }
        }

        std::optional<LiveQuotaResult> fetched;
        const auto shell = WorkspaceAgentResume::ResolveSystemCommandProcessorPath();
        const auto claude = WorkspaceAgentResume::ResolveAgentCliPath(WorkspaceAgentResume::ClaudeProvider, false);
        if (!shell.empty() && !claude.empty() && WorkspaceAgentResume::IsSafeResolvedCliPath(claude))
        {
            const auto resolvedProxy = WorkspaceProxyConfig::ResolveForAgent(
                WorkspaceProxyConfig::ActiveSettings(),
                WorkspaceAgentResume::ClaudeProvider,
                std::nullopt,
                true);
            auto envBlock = WorkspaceProxyConfig::BuildProcessEnvironmentBlock(
                {},
                WorkspaceProxyConfig::ToEnvironmentMap(resolvedProxy));

            auto cmdLine = fmt::format(
                LR"("{}" /d /v:off /s /c ""{}" -p "/usage" --output-format json --no-session-persistence --strict-mcp-config --setting-sources """)",
                shell,
                claude);
            const auto output = RunCapturedProcess(
                shell.c_str(),
                std::move(cmdLine),
                nullptr,
                envBlock.data(),
                std::chrono::steady_clock::now() + timeout,
                128 * 1024,
                32 * 1024);
            if (output.Status == CommandStatus::Completed && !output.Stdout.empty())
            {
                fetched = ParseClaudeUsageOutput(output.Stdout, nowEpochMs());
            }
        }

        {
            std::scoped_lock lock{ g_quotaCacheMutex };
            g_claudeCache.LastAttempt = std::chrono::steady_clock::now();
            g_claudeCache.HasAttempted = true;
            if (fetched.has_value())
            {
                g_claudeCache.Value = fetched;
            }
            return g_claudeCache.Value;
        }
    }
}
