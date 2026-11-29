// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <shlobj_core.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wil/resource.h>
#include <winrt/Windows.Data.Json.h>

namespace winrt::TerminalApp::implementation
{
    struct UsageTimeBucket
    {
        int64_t StartMs{ 0 };
        std::wstring Label;
        std::wstring DateLabel;
        uint64_t ClaudeTokens{ 0 };
        uint64_t CodexTokens{ 0 };
        uint64_t AgyTokens{ 0 };

        uint64_t TotalTokens() const noexcept
        {
            return ClaudeTokens + CodexTokens + AgyTokens;
        }

        uint64_t TokensForProvider(const std::wstring_view provider) const noexcept
        {
            if (provider == L"claude")
            {
                return ClaudeTokens;
            }
            if (provider == L"codex")
            {
                return CodexTokens;
            }
            if (provider == L"agy")
            {
                return AgyTokens;
            }
            return TotalTokens();
        }
    };

    struct UsageModelEntry
    {
        std::wstring Model;
        std::wstring Provider;
        uint64_t TotalTokens{ 0 };
        uint64_t InputTokens{ 0 };
        uint64_t OutputTokens{ 0 };
        uint64_t CacheReadTokens{ 0 };
        uint64_t CacheWriteTokens{ 0 };
        double EstimatedCostUsd{ 0.0 };
    };

    struct UsageRateLimitWindow
    {
        bool Valid{ false };
        double UsedPercent{ 0.0 };
        uint32_t WindowMinutes{ 0 };
        int64_t ResetsAtMs{ 0 };
    };

    struct UsageProviderSummary
    {
        std::wstring Provider;
        std::wstring CurrentModel;
        uint64_t Last24hTokens{ 0 };
        uint64_t WeekTokens{ 0 };
        uint64_t InputTokensWeek{ 0 };
        uint64_t OutputTokensWeek{ 0 };
        uint64_t CacheReadTokensWeek{ 0 };
        uint64_t CacheWriteTokensWeek{ 0 };
        uint32_t CacheHitPercent{ 0 };
        uint32_t Sessions7d{ 0 };
        uint32_t Turns7d{ 0 };
        double EstimatedCost24hUsd{ 0.0 };
        double EstimatedCostWeekUsd{ 0.0 };
        int64_t UpdatedAtMs{ 0 };
        int64_t RateLimitsUpdatedAtMs{ 0 };
        UsageRateLimitWindow PrimaryLimit{};
        UsageRateLimitWindow SecondaryLimit{};
    };

    struct WorkspaceUsageSnapshot
    {
        UsageProviderSummary Claude{ L"claude" };
        UsageProviderSummary Codex{ L"codex" };
        UsageProviderSummary Agy{ L"agy" };
        std::array<UsageTimeBucket, 24> Buckets24h{};
        std::array<UsageTimeBucket, 7> Buckets7d{};
        std::vector<UsageModelEntry> Models24h;
        std::vector<UsageModelEntry> Models7d;
        uint64_t TotalLast24hTokens{ 0 };
        uint64_t TotalWeekTokens{ 0 };
        double TotalEstimatedCost24hUsd{ 0.0 };
        double TotalEstimatedCostWeekUsd{ 0.0 };
        uint32_t TotalCacheHitPercent{ 0 };
        int64_t GeneratedAtMs{ 0 };
    };

    class WorkspaceUsageInspector final
    {
    public:
        static double EstimateCostUsd(const std::wstring_view provider,
                                      const std::wstring_view model,
                                      const uint64_t input,
                                      const uint64_t output,
                                      const uint64_t cacheRead,
                                      const uint64_t cacheWrite) noexcept
        {
            const auto lowered = _toLowerAscii(model);
            if (provider == L"claude")
            {
                double inRate = 3.0;
                double outRate = 15.0;
                double crRate = 0.30;
                double cwRate = 3.75;
                if (lowered.find(L"opus") != std::wstring::npos)
                {
                    inRate = 15.0;
                    outRate = 75.0;
                    crRate = 1.50;
                    cwRate = 18.75;
                }
                else if (lowered.find(L"haiku") != std::wstring::npos)
                {
                    inRate = 0.80;
                    outRate = 4.0;
                    crRate = 0.08;
                    cwRate = 1.00;
                }
                return (static_cast<double>(input) * inRate +
                        static_cast<double>(output) * outRate +
                        static_cast<double>(cacheRead) * crRate +
                        static_cast<double>(cacheWrite) * cwRate) /
                       1'000'000.0;
            }

            if (provider == L"codex")
            {
                double inRate = 2.50;
                double outRate = 10.0;
                double crRate = 0.25;
                if (lowered.find(L"mini") != std::wstring::npos || lowered.find(L"nano") != std::wstring::npos)
                {
                    inRate = 0.40;
                    outRate = 1.60;
                    crRate = 0.04;
                }
                else if (lowered.find(L"o3") != std::wstring::npos || lowered.find(L"pro") != std::wstring::npos)
                {
                    inRate = 10.0;
                    outRate = 40.0;
                    crRate = 1.00;
                }
                const auto nonCached = input > cacheRead ? (input - cacheRead) : 0ull;
                return (static_cast<double>(nonCached) * inRate +
                        static_cast<double>(cacheRead) * crRate +
                        static_cast<double>(output) * outRate) /
                       1'000'000.0;
            }

            // Antigravity (agy) / Gemini
            double inRate = 1.25;
            double outRate = 10.0;
            double crRate = 0.125;
            if (lowered.find(L"flash") != std::wstring::npos || lowered.find(L"lite") != std::wstring::npos)
            {
                inRate = 0.30;
                outRate = 2.50;
                crRate = 0.03;
            }
            return (static_cast<double>(input) * inRate +
                    static_cast<double>(cacheRead) * crRate +
                    static_cast<double>(output) * outRate) /
                   1'000'000.0;
        }

        static std::wstring FormatTokens(const uint64_t tokens)
        {
            wchar_t buf[64]{};
            if (tokens >= 1'000'000'000ull)
            {
                const auto val = static_cast<double>(tokens) / 1'000'000'000.0;
                swprintf_s(buf, L"%.2fB", val);
                std::wstring out{ buf };
                if (out.ends_with(L".00B"))
                {
                    out.replace(out.size() - 4, 4, L"B");
                }
                return out;
            }
            if (tokens >= 1'000'000ull)
            {
                swprintf_s(buf, L"%.1fM", static_cast<double>(tokens) / 1'000'000.0);
                return buf;
            }
            if (tokens >= 1'000ull)
            {
                swprintf_s(buf, L"%.1fK", static_cast<double>(tokens) / 1'000.0);
                return buf;
            }
            return std::to_wstring(tokens);
        }

        static std::wstring FormatUsd(const double usd)
        {
            wchar_t buf[64]{};
            swprintf_s(buf, L"$%.2f", std::max(0.0, usd));
            return buf;
        }

        static std::wstring FormatResetCountdown(const int64_t resetsAtMs, const int64_t nowMs)
        {
            if (resetsAtMs <= 0)
            {
                return {};
            }
            const auto diffMs = resetsAtMs - nowMs;
            if (diffMs <= 0)
            {
                return L"<1m";
            }
            const auto totalMin = diffMs / 60'000;
            const auto days = totalMin / 1440;
            const auto hours = (totalMin % 1440) / 60;
            const auto mins = totalMin % 60;
            wchar_t buf[64]{};
            if (days > 0)
            {
                swprintf_s(buf, L"%lldd %lldh", days, hours);
                return buf;
            }
            if (hours > 0)
            {
                swprintf_s(buf, L"%lldh %lldm", hours, mins);
                return buf;
            }
            swprintf_s(buf, L"%lldm", std::max<int64_t>(1, mins));
            return buf;
        }

        static std::wstring FormatRelativeAge(const int64_t updatedAtMs, const int64_t nowMs)
        {
            if (updatedAtMs <= 0)
            {
                return L"--";
            }
            const auto diffMs = std::max<int64_t>(0, nowMs - updatedAtMs);
            const auto mins = diffMs / 60'000;
            if (mins < 1)
            {
                return L"now";
            }
            wchar_t buf[64]{};
            if (mins < 60)
            {
                swprintf_s(buf, L"%lldm", mins);
                return buf;
            }
            const auto hours = mins / 60;
            if (hours < 48)
            {
                swprintf_s(buf, L"%lldh", hours);
                return buf;
            }
            swprintf_s(buf, L"%lldd", hours / 24);
            return buf;
        }

        static std::optional<int64_t> ParseIso8601TimestampMs(const std::wstring_view text) noexcept
        {
            if (text.size() < 19)
            {
                return std::nullopt;
            }
            auto parseDigits = [&](const size_t pos, const size_t count, int& out) -> bool {
                if (pos + count > text.size())
                {
                    return false;
                }
                int value = 0;
                for (size_t i = 0; i < count; ++i)
                {
                    const auto ch = text[pos + i];
                    if (ch < L'0' || ch > L'9')
                    {
                        return false;
                    }
                    value = value * 10 + (ch - L'0');
                }
                out = value;
                return true;
            };

            int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
            if (!parseDigits(0, 4, year) || text[4] != L'-' ||
                !parseDigits(5, 2, month) || text[7] != L'-' ||
                !parseDigits(8, 2, day) || (text[10] != L'T' && text[10] != L' ') ||
                !parseDigits(11, 2, hour) || text[13] != L':' ||
                !parseDigits(14, 2, minute) || text[16] != L':' ||
                !parseDigits(17, 2, second))
            {
                return std::nullopt;
            }
            if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
            {
                return std::nullopt;
            }

            size_t idx = 19;
            int millis = 0;
            if (idx < text.size() && text[idx] == L'.')
            {
                ++idx;
                int scale = 100;
                while (idx < text.size() && text[idx] >= L'0' && text[idx] <= L'9')
                {
                    if (scale > 0)
                    {
                        millis += (text[idx] - L'0') * scale;
                        scale /= 10;
                    }
                    ++idx;
                }
            }

            int tzOffsetMinutes = 0;
            if (idx < text.size() && (text[idx] == L'+' || text[idx] == L'-'))
            {
                const int sign = text[idx] == L'-' ? -1 : 1;
                ++idx;
                int tzH = 0, tzM = 0;
                if (parseDigits(idx, 2, tzH))
                {
                    idx += 2;
                    if (idx < text.size() && text[idx] == L':')
                    {
                        ++idx;
                    }
                    parseDigits(idx, 2, tzM);
                    tzOffsetMinutes = sign * (tzH * 60 + tzM);
                }
            }

            const int64_t days = _daysFromCivil(year, month, day);
            const int64_t totalSeconds = days * 86'400ll +
                                         static_cast<int64_t>(hour) * 3600ll +
                                         static_cast<int64_t>(minute) * 60ll +
                                         static_cast<int64_t>(second) -
                                         static_cast<int64_t>(tzOffsetMinutes) * 60ll;
            return totalSeconds * 1000ll + millis;
        }

        static WorkspaceUsageSnapshot InspectCurrentUser()
        {
            wil::unique_cotaskmem_string profilePath;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profilePath)) && profilePath)
            {
                return Inspect(std::filesystem::path{ profilePath.get() });
            }
            return {};
        }

        static WorkspaceUsageSnapshot Inspect(const std::filesystem::path& homeDir, int64_t nowMs = 0)
        {
            if (nowMs <= 0)
            {
                nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
            }

            WorkspaceUsageSnapshot snap{};
            snap.GeneratedAtMs = nowMs;

            const int64_t currentHourStart = _floorToLocalHourMs(nowMs);
            const int64_t oldest24hStart = currentHourStart - 23ll * 3'600'000ll;
            const int64_t todayStart = _startOfLocalDayMs(nowMs);
            const int64_t oldest7dStart = todayStart - 6ll * 86'400'000ll;
            const int64_t cutoff24h = nowMs - 24ll * 3'600'000ll;
            const int64_t cutoff7d = nowMs - 7ll * 86'400'000ll;

            static constexpr std::array<const wchar_t*, 7> DayNames{ L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat" };

            for (size_t i = 0; i < 24; ++i)
            {
                const int64_t startMs = oldest24hStart + static_cast<int64_t>(i) * 3'600'000ll;
                const auto localTm = _toLocalTm(startMs);
                wchar_t labelBuf[16]{};
                swprintf_s(labelBuf, L"%02d:00", localTm.tm_hour);
                snap.Buckets24h[i].StartMs = startMs;
                snap.Buckets24h[i].Label = labelBuf;
            }
            for (size_t i = 0; i < 7; ++i)
            {
                const int64_t startMs = oldest7dStart + static_cast<int64_t>(i) * 86'400'000ll;
                const auto localTm = _toLocalTm(startMs);
                wchar_t dateBuf[16]{};
                swprintf_s(dateBuf, L"%02d/%02d", localTm.tm_mon + 1, localTm.tm_mday);
                snap.Buckets7d[i].StartMs = startMs;
                snap.Buckets7d[i].Label = DayNames[static_cast<size_t>(std::clamp(localTm.tm_wday, 0, 6))];
                snap.Buckets7d[i].DateLabel = dateBuf;
            }

            std::unordered_map<std::wstring, UsageModelEntry> models24hMap;
            std::unordered_map<std::wstring, UsageModelEntry> models7dMap;

            const auto recordEvent = [&](const std::wstring_view provider,
                                         const std::wstring& modelName,
                                         const int64_t tsMs,
                                         const uint64_t input,
                                         const uint64_t output,
                                         const uint64_t cacheRead,
                                         const uint64_t cacheWrite,
                                         const uint64_t total,
                                         UsageProviderSummary& target) {
                if (tsMs < cutoff7d || total == 0)
                {
                    return;
                }
                const auto cleanModel = modelName.empty() ? std::wstring{ provider } : modelName;
                const auto costUsd = EstimateCostUsd(provider, cleanModel, input, output, cacheRead, cacheWrite);

                if (tsMs > target.UpdatedAtMs)
                {
                    target.UpdatedAtMs = tsMs;
                }
                target.WeekTokens += total;
                target.InputTokensWeek += input;
                target.OutputTokensWeek += output;
                target.CacheReadTokensWeek += cacheRead;
                target.CacheWriteTokensWeek += cacheWrite;
                target.EstimatedCostWeekUsd += costUsd;
                target.Turns7d += 1;

                if (tsMs >= cutoff24h)
                {
                    target.Last24hTokens += total;
                    target.EstimatedCost24hUsd += costUsd;
                }

                const auto addModel = [&](std::unordered_map<std::wstring, UsageModelEntry>& map) {
                    auto key = std::wstring{ provider } + L"::" + cleanModel;
                    auto& entry = map[key];
                    if (entry.Model.empty())
                    {
                        entry.Model = cleanModel;
                        entry.Provider = std::wstring{ provider };
                    }
                    entry.TotalTokens += total;
                    entry.InputTokens += input;
                    entry.OutputTokens += output;
                    entry.CacheReadTokens += cacheRead;
                    entry.CacheWriteTokens += cacheWrite;
                    entry.EstimatedCostUsd += costUsd;
                };

                if (tsMs >= oldest24hStart)
                {
                    const auto idx = (tsMs - oldest24hStart) / 3'600'000ll;
                    if (idx >= 0 && idx < 24)
                    {
                        auto& b = snap.Buckets24h[static_cast<size_t>(idx)];
                        if (provider == L"claude")
                        {
                            b.ClaudeTokens += total;
                        }
                        else if (provider == L"codex")
                        {
                            b.CodexTokens += total;
                        }
                        else
                        {
                            b.AgyTokens += total;
                        }
                    }
                    addModel(models24hMap);
                }

                if (tsMs >= oldest7dStart)
                {
                    const auto idx = (tsMs - oldest7dStart) / 86'400'000ll;
                    if (idx >= 0 && idx < 7)
                    {
                        auto& b = snap.Buckets7d[static_cast<size_t>(idx)];
                        if (provider == L"claude")
                        {
                            b.ClaudeTokens += total;
                        }
                        else if (provider == L"codex")
                        {
                            b.CodexTokens += total;
                        }
                        else
                        {
                            b.AgyTokens += total;
                        }
                    }
                    addModel(models7dMap);
                }
            };

            _scanClaude(homeDir / L".claude", cutoff7d, snap.Claude, recordEvent);
            _scanCodex(homeDir / L".codex", cutoff7d, snap.Codex, recordEvent);
            _scanAgy(homeDir / L".gemini" / L"antigravity-cli", cutoff7d, snap.Agy, recordEvent);

            const auto claudePrompt = snap.Claude.InputTokensWeek + snap.Claude.CacheReadTokensWeek + snap.Claude.CacheWriteTokensWeek;
            snap.Claude.CacheHitPercent = claudePrompt > 0 ? static_cast<uint32_t>(std::llround(static_cast<double>(snap.Claude.CacheReadTokensWeek) * 100.0 / static_cast<double>(claudePrompt))) : 0u;
            snap.Codex.CacheHitPercent = snap.Codex.InputTokensWeek > 0 ? static_cast<uint32_t>(std::llround(static_cast<double>(snap.Codex.CacheReadTokensWeek) * 100.0 / static_cast<double>(snap.Codex.InputTokensWeek))) : 0u;
            const auto agyPrompt = snap.Agy.InputTokensWeek + snap.Agy.CacheReadTokensWeek;
            snap.Agy.CacheHitPercent = agyPrompt > 0 ? static_cast<uint32_t>(std::llround(static_cast<double>(snap.Agy.CacheReadTokensWeek) * 100.0 / static_cast<double>(agyPrompt))) : 0u;

            snap.TotalLast24hTokens = snap.Claude.Last24hTokens + snap.Codex.Last24hTokens + snap.Agy.Last24hTokens;
            snap.TotalWeekTokens = snap.Claude.WeekTokens + snap.Codex.WeekTokens + snap.Agy.WeekTokens;
            snap.TotalEstimatedCost24hUsd = snap.Claude.EstimatedCost24hUsd + snap.Codex.EstimatedCost24hUsd + snap.Agy.EstimatedCost24hUsd;
            snap.TotalEstimatedCostWeekUsd = snap.Claude.EstimatedCostWeekUsd + snap.Codex.EstimatedCostWeekUsd + snap.Agy.EstimatedCostWeekUsd;

            const auto totalPrompt = claudePrompt + snap.Codex.InputTokensWeek + agyPrompt;
            const auto totalCacheRead = snap.Claude.CacheReadTokensWeek + snap.Codex.CacheReadTokensWeek + snap.Agy.CacheReadTokensWeek;
            snap.TotalCacheHitPercent = totalPrompt > 0 ? static_cast<uint32_t>(std::llround(static_cast<double>(totalCacheRead) * 100.0 / static_cast<double>(totalPrompt))) : 0u;

            const auto sortModels = [](std::unordered_map<std::wstring, UsageModelEntry>& map) {
                std::vector<UsageModelEntry> list;
                list.reserve(map.size());
                for (auto& [_, entry] : map)
                {
                    list.emplace_back(std::move(entry));
                }
                std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
                    return a.TotalTokens > b.TotalTokens;
                });
                if (list.size() > 10)
                {
                    list.resize(10);
                }
                return list;
            };
            snap.Models24h = sortModels(models24hMap);
            snap.Models7d = sortModels(models7dMap);
            return snap;
        }

    private:
        struct RecentFile
        {
            std::filesystem::path Path;
            int64_t MtimeMs{ 0 };
        };

        static std::wstring _toLowerAscii(const std::wstring_view text)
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

        static int64_t _daysFromCivil(int y, int m, int d) noexcept
        {
            y -= m <= 2;
            const int era = (y >= 0 ? y : y - 399) / 400;
            const unsigned yoe = static_cast<unsigned>(y - era * 400);
            const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
            const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
            return static_cast<int64_t>(era) * 146097ll + static_cast<int64_t>(doe) - 719468ll;
        }

        static std::tm _toLocalTm(const int64_t epochMs) noexcept
        {
            const std::time_t secs = static_cast<std::time_t>(epochMs / 1000ll);
            std::tm out{};
            localtime_s(&out, &secs);
            return out;
        }

        static int64_t _floorToLocalHourMs(const int64_t epochMs) noexcept
        {
            auto tmVal = _toLocalTm(epochMs);
            tmVal.tm_min = 0;
            tmVal.tm_sec = 0;
            tmVal.tm_isdst = -1;
            const auto secs = std::mktime(&tmVal);
            return secs > 0 ? static_cast<int64_t>(secs) * 1000ll : (epochMs - (epochMs % 3'600'000ll));
        }

        static int64_t _startOfLocalDayMs(const int64_t epochMs) noexcept
        {
            auto tmVal = _toLocalTm(epochMs);
            tmVal.tm_hour = 0;
            tmVal.tm_min = 0;
            tmVal.tm_sec = 0;
            tmVal.tm_isdst = -1;
            const auto secs = std::mktime(&tmVal);
            return secs > 0 ? static_cast<int64_t>(secs) * 1000ll : (epochMs - (epochMs % 86'400'000ll));
        }

        static int64_t _fileTimeToEpochMs(const std::filesystem::file_time_type ft) noexcept
        {
            try
            {
                const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(ft);
                return std::chrono::duration_cast<std::chrono::milliseconds>(sys.time_since_epoch()).count();
            }
            catch (...)
            {
                return 0;
            }
        }

        static std::vector<RecentFile> _listRecentFiles(const std::filesystem::path& rootDir,
                                                        const int64_t cutoffMs,
                                                        const size_t maxFiles,
                                                        const std::wstring_view exactFilename = {})
        {
            std::vector<RecentFile> files;
            std::error_code ec;
            if (!std::filesystem::exists(rootDir, ec) || ec)
            {
                return files;
            }

            std::filesystem::recursive_directory_iterator it{
                rootDir,
                std::filesystem::directory_options::skip_permission_denied,
                ec
            };
            for (const std::filesystem::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
            {
                if (it.depth() > 6)
                {
                    it.disable_recursion_pending();
                    continue;
                }
                std::error_code entryEc;
                if (!it->is_regular_file(entryEc) || entryEc)
                {
                    continue;
                }
                const auto& path = it->path();
                if (path.extension() != L".jsonl")
                {
                    continue;
                }
                if (!exactFilename.empty() && path.filename().wstring() != exactFilename)
                {
                    continue;
                }
                const auto mtimeMs = _fileTimeToEpochMs(it->last_write_time(entryEc));
                if (!entryEc && mtimeMs >= cutoffMs)
                {
                    files.push_back({ path, mtimeMs });
                }
            }

            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
                return a.MtimeMs > b.MtimeMs;
            });
            if (files.size() > maxFiles)
            {
                files.resize(maxFiles);
            }
            return files;
        }

        static std::vector<std::string> _readTailLines(const std::filesystem::path& filePath, const size_t maxBytes)
        {
            std::vector<std::string> lines;
            std::ifstream input{ filePath, std::ios::binary | std::ios::ate };
            if (!input.is_open())
            {
                return lines;
            }
            const auto fileSize = input.tellg();
            if (fileSize <= 0)
            {
                return lines;
            }
            const auto readSize = static_cast<size_t>(std::min<std::streamoff>(fileSize, static_cast<std::streamoff>(maxBytes)));
            input.seekg(fileSize - static_cast<std::streamoff>(readSize));
            std::string buffer(readSize, '\0');
            input.read(buffer.data(), static_cast<std::streamsize>(readSize));
            buffer.resize(static_cast<size_t>(input.gcount()));

            size_t start = 0;
            while (start < buffer.size())
            {
                const auto nl = buffer.find('\n', start);
                const auto end = nl == std::string::npos ? buffer.size() : nl;
                auto len = end - start;
                if (len > 0 && buffer[start + len - 1] == '\r')
                {
                    --len;
                }
                if (len > 0)
                {
                    lines.emplace_back(buffer.data() + start, len);
                }
                if (nl == std::string::npos)
                {
                    break;
                }
                start = nl + 1;
            }
            return lines;
        }

        static int64_t _readJsonTimestampMs(const winrt::Windows::Data::Json::JsonObject& obj,
                                            const winrt::hstring& key,
                                            const int64_t fallbackMs)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj.HasKey(key))
            {
                return fallbackMs;
            }
            const auto val = obj.GetNamedValue(key);
            if (val.ValueType() == JsonValueType::Number)
            {
                const auto num = val.GetNumber();
                return num > 1e12 ? static_cast<int64_t>(num) : static_cast<int64_t>(num * 1000.0);
            }
            if (val.ValueType() == JsonValueType::String)
            {
                if (const auto parsed = ParseIso8601TimestampMs(val.GetString()))
                {
                    return parsed.value();
                }
            }
            return fallbackMs;
        }

        static uint64_t _readJsonUInt64(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj.HasKey(key))
            {
                return 0;
            }
            const auto val = obj.GetNamedValue(key);
            if (val.ValueType() == JsonValueType::Number)
            {
                const auto num = val.GetNumber();
                return num > 0.0 ? static_cast<uint64_t>(num) : 0ull;
            }
            return 0;
        }

        template<typename RecordFn>
        static void _scanClaude(const std::filesystem::path& claudeDir,
                                const int64_t cutoff7d,
                                UsageProviderSummary& target,
                                RecordFn&& recordEvent)
        {
            using namespace winrt::Windows::Data::Json;
            std::wstring defaultModel;
            {
                const auto settingsLines = _readTailLines(claudeDir / L"settings.json", 64 * 1024);
                std::string raw;
                for (const auto& l : settingsLines)
                {
                    raw += l;
                    raw += '\n';
                }
                JsonObject obj{ nullptr };
                if (!raw.empty() && JsonObject::TryParse(winrt::to_hstring(raw), obj) && obj)
                {
                    if (obj.HasKey(L"env") && obj.GetNamedValue(L"env").ValueType() == JsonValueType::Object)
                    {
                        const auto envObj = obj.GetNamedObject(L"env");
                        if (envObj.HasKey(L"ANTHROPIC_MODEL") && envObj.GetNamedValue(L"ANTHROPIC_MODEL").ValueType() == JsonValueType::String)
                        {
                            defaultModel = envObj.GetNamedString(L"ANTHROPIC_MODEL");
                        }
                    }
                    if (defaultModel.empty() && obj.HasKey(L"model") && obj.GetNamedValue(L"model").ValueType() == JsonValueType::String)
                    {
                        defaultModel = obj.GetNamedString(L"model");
                    }
                }
            }
            target.CurrentModel = defaultModel;

            const auto files = _listRecentFiles(claudeDir / L"projects", cutoff7d, 80);
            for (const auto& file : files)
            {
                const auto lines = _readTailLines(file.Path, 1024 * 1024);
                std::wstring sessionModel = defaultModel;
                bool hasSessionEvent = false;
                for (const auto& line : lines)
                {
                    if (line.find("\"usage\"") == std::string::npos)
                    {
                        continue;
                    }
                    JsonObject obj{ nullptr };
                    if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                    {
                        continue;
                    }
                    if (!obj.HasKey(L"message") || obj.GetNamedValue(L"message").ValueType() != JsonValueType::Object)
                    {
                        continue;
                    }
                    const auto msg = obj.GetNamedObject(L"message");
                    if (!msg.HasKey(L"usage") || msg.GetNamedValue(L"usage").ValueType() != JsonValueType::Object)
                    {
                        continue;
                    }
                    const auto usage = msg.GetNamedObject(L"usage");
                    const auto input = _readJsonUInt64(usage, L"input_tokens");
                    const auto output = _readJsonUInt64(usage, L"output_tokens");
                    const auto cacheRead = _readJsonUInt64(usage, L"cache_read_input_tokens");
                    const auto cacheWrite = _readJsonUInt64(usage, L"cache_creation_input_tokens");
                    const auto total = input + output + cacheRead + cacheWrite;
                    if (total == 0)
                    {
                        continue;
                    }
                    if (msg.HasKey(L"model") && msg.GetNamedValue(L"model").ValueType() == JsonValueType::String)
                    {
                        sessionModel = msg.GetNamedString(L"model");
                    }
                    const auto ts = _readJsonTimestampMs(obj, L"timestamp", file.MtimeMs);
                    if (ts >= cutoff7d)
                    {
                        hasSessionEvent = true;
                    }
                    recordEvent(L"claude", sessionModel, ts, input, output, cacheRead, cacheWrite, total, target);
                }
                if (hasSessionEvent)
                {
                    target.Sessions7d += 1;
                    if (target.CurrentModel.empty() && !sessionModel.empty())
                    {
                        target.CurrentModel = sessionModel;
                    }
                }
            }
        }

        template<typename RecordFn>
        static void _scanCodex(const std::filesystem::path& codexDir,
                               const int64_t cutoff7d,
                               UsageProviderSummary& target,
                               RecordFn&& recordEvent)
        {
            using namespace winrt::Windows::Data::Json;
            std::wstring defaultModel;
            {
                const auto lines = _readTailLines(codexDir / L"config.toml", 32 * 1024);
                for (const auto& line : lines)
                {
                    const auto trimmed = line.find_first_not_of(" \t");
                    if (trimmed == std::string::npos)
                    {
                        continue;
                    }
                    if (line[trimmed] == '[')
                    {
                        break;
                    }
                    if (line.compare(trimmed, 5, "model") == 0)
                    {
                        const auto eq = line.find('=', trimmed + 5);
                        const auto q1 = eq != std::string::npos ? line.find('"', eq) : std::string::npos;
                        const auto q2 = q1 != std::string::npos ? line.find('"', q1 + 1) : std::string::npos;
                        if (q2 != std::string::npos && q2 > q1 + 1)
                        {
                            defaultModel = std::wstring{ winrt::to_hstring(line.substr(q1 + 1, q2 - q1 - 1)) };
                            break;
                        }
                    }
                }
            }
            target.CurrentModel = defaultModel;

            const auto parseWindow = [&](const JsonObject& limitsObj, const winrt::hstring& key) -> UsageRateLimitWindow {
                UsageRateLimitWindow w{};
                if (!limitsObj.HasKey(key) || limitsObj.GetNamedValue(key).ValueType() != JsonValueType::Object)
                {
                    return w;
                }
                const auto raw = limitsObj.GetNamedObject(key);
                w.Valid = true;
                if (raw.HasKey(L"used_percent") && raw.GetNamedValue(L"used_percent").ValueType() == JsonValueType::Number)
                {
                    w.UsedPercent = raw.GetNamedNumber(L"used_percent");
                }
                else if (raw.HasKey(L"usedPercent") && raw.GetNamedValue(L"usedPercent").ValueType() == JsonValueType::Number)
                {
                    w.UsedPercent = raw.GetNamedNumber(L"usedPercent");
                }
                if (raw.HasKey(L"window_minutes") && raw.GetNamedValue(L"window_minutes").ValueType() == JsonValueType::Number)
                {
                    w.WindowMinutes = static_cast<uint32_t>(raw.GetNamedNumber(L"window_minutes"));
                }
                w.ResetsAtMs = _readJsonTimestampMs(raw, L"resets_at", _readJsonTimestampMs(raw, L"resetsAt", 0));
                return w;
            };

            const auto files = _listRecentFiles(codexDir / L"sessions", cutoff7d, 80);
            for (const auto& file : files)
            {
                const auto lines = _readTailLines(file.Path, 1024 * 1024);
                std::wstring activeModel = defaultModel;
                bool hasPrev = false;
                uint64_t prevIn = 0, prevOut = 0, prevCr = 0, prevCw = 0, prevTot = 0;
                bool hasSessionEvent = false;

                for (const auto& line : lines)
                {
                    const bool isCtx = line.find("\"turn_context\"") != std::string::npos || line.find("\"session_meta\"") != std::string::npos;
                    const bool isTok = line.find("\"token_count\"") != std::string::npos || line.find("\"rate_limits\"") != std::string::npos;
                    if (!isCtx && !isTok)
                    {
                        continue;
                    }
                    JsonObject obj{ nullptr };
                    if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                    {
                        continue;
                    }
                    if (!obj.HasKey(L"payload") || obj.GetNamedValue(L"payload").ValueType() != JsonValueType::Object)
                    {
                        continue;
                    }
                    const auto payload = obj.GetNamedObject(L"payload");
                    const auto topType = obj.HasKey(L"type") && obj.GetNamedValue(L"type").ValueType() == JsonValueType::String ? obj.GetNamedString(L"type") : winrt::hstring{};
                    if (topType == L"turn_context" || topType == L"session_meta")
                    {
                        if (payload.HasKey(L"model") && payload.GetNamedValue(L"model").ValueType() == JsonValueType::String)
                        {
                            const auto m = payload.GetNamedString(L"model");
                            if (!m.empty())
                            {
                                activeModel = m;
                            }
                        }
                        continue;
                    }
                    if (!payload.HasKey(L"type") || payload.GetNamedValue(L"type").ValueType() != JsonValueType::String ||
                        payload.GetNamedString(L"type") != L"token_count")
                    {
                        continue;
                    }

                    const auto ts = _readJsonTimestampMs(obj, L"timestamp", file.MtimeMs);
                    if (payload.HasKey(L"info") && payload.GetNamedValue(L"info").ValueType() == JsonValueType::Object)
                    {
                        const auto info = payload.GetNamedObject(L"info");
                        if (info.HasKey(L"total_token_usage") && info.GetNamedValue(L"total_token_usage").ValueType() == JsonValueType::Object)
                        {
                            const auto u = info.GetNamedObject(L"total_token_usage");
                            const auto inTok = _readJsonUInt64(u, L"input_tokens");
                            const auto outTok = _readJsonUInt64(u, L"output_tokens");
                            const auto crTok = _readJsonUInt64(u, L"cached_input_tokens");
                            const auto cwTok = _readJsonUInt64(u, L"cache_write_input_tokens");
                            auto totTok = _readJsonUInt64(u, L"total_tokens");
                            if (totTok == 0)
                            {
                                totTok = inTok + outTok;
                            }

                            uint64_t dIn = inTok, dOut = outTok, dCr = crTok, dCw = cwTok, dTot = totTok;
                            if (hasPrev && totTok >= prevTot)
                            {
                                dIn = inTok > prevIn ? inTok - prevIn : 0;
                                dOut = outTok > prevOut ? outTok - prevOut : 0;
                                dCr = crTok > prevCr ? crTok - prevCr : 0;
                                dCw = cwTok > prevCw ? cwTok - prevCw : 0;
                                dTot = totTok - prevTot;
                            }
                            prevIn = inTok;
                            prevOut = outTok;
                            prevCr = crTok;
                            prevCw = cwTok;
                            prevTot = totTok;
                            hasPrev = true;

                            if (dTot > 0)
                            {
                                if (ts >= cutoff7d)
                                {
                                    hasSessionEvent = true;
                                }
                                recordEvent(L"codex", activeModel, ts, dIn, dOut, dCr, dCw, dTot, target);
                            }
                        }
                    }

                    if (!target.PrimaryLimit.Valid && !target.SecondaryLimit.Valid &&
                        payload.HasKey(L"rate_limits") && payload.GetNamedValue(L"rate_limits").ValueType() == JsonValueType::Object)
                    {
                        const auto rl = payload.GetNamedObject(L"rate_limits");
                        target.PrimaryLimit = parseWindow(rl, L"primary");
                        target.SecondaryLimit = parseWindow(rl, L"secondary");
                        target.RateLimitsUpdatedAtMs = ts;
                    }
                }

                if (hasSessionEvent)
                {
                    target.Sessions7d += 1;
                    if (target.CurrentModel.empty() && !activeModel.empty())
                    {
                        target.CurrentModel = activeModel;
                    }
                }
            }
        }

        template<typename RecordFn>
        static void _scanAgy(const std::filesystem::path& agyDir,
                             const int64_t cutoff7d,
                             UsageProviderSummary& target,
                             RecordFn&& recordEvent)
        {
            using namespace winrt::Windows::Data::Json;
            std::wstring defaultModel;
            {
                const auto lines = _readTailLines(agyDir / L"settings.json", 32 * 1024);
                std::string raw;
                for (const auto& l : lines)
                {
                    raw += l;
                    raw += '\n';
                }
                JsonObject obj{ nullptr };
                if (!raw.empty() && JsonObject::TryParse(winrt::to_hstring(raw), obj) && obj)
                {
                    if (obj.HasKey(L"model") && obj.GetNamedValue(L"model").ValueType() == JsonValueType::String)
                    {
                        defaultModel = obj.GetNamedString(L"model");
                    }
                }
            }
            target.CurrentModel = defaultModel;

            const auto files = _listRecentFiles(agyDir / L"brain", cutoff7d, 80, L"transcript.jsonl");
            for (const auto& file : files)
            {
                const auto lines = _readTailLines(file.Path, 1536 * 1024);
                std::wstring sessionModel = defaultModel;
                bool hasSessionEvent = false;
                for (const auto& line : lines)
                {
                    if (line.find("\"input_tokens\"") == std::string::npos &&
                        line.find("\"output_tokens\"") == std::string::npos)
                    {
                        continue;
                    }
                    JsonObject obj{ nullptr };
                    if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                    {
                        continue;
                    }
                    const auto input = _readJsonUInt64(obj, L"input_tokens");
                    const auto output = _readJsonUInt64(obj, L"output_tokens");
                    const auto cacheRead = _readJsonUInt64(obj, L"cache_read_tokens");
                    const auto total = input + output + cacheRead;
                    if (total == 0)
                    {
                        continue;
                    }
                    if (obj.HasKey(L"model") && obj.GetNamedValue(L"model").ValueType() == JsonValueType::String)
                    {
                        const auto m = obj.GetNamedString(L"model");
                        if (!m.empty())
                        {
                            sessionModel = m;
                        }
                    }
                    const auto ts = _readJsonTimestampMs(obj, L"created_at", _readJsonTimestampMs(obj, L"timestamp", file.MtimeMs));
                    if (ts >= cutoff7d)
                    {
                        hasSessionEvent = true;
                    }
                    recordEvent(L"agy", sessionModel.empty() ? std::wstring{ L"antigravity" } : sessionModel, ts, input, output, cacheRead, 0, total, target);
                }
                if (hasSessionEvent)
                {
                    target.Sessions7d += 1;
                    if (target.CurrentModel.empty() && !sessionModel.empty())
                    {
                        target.CurrentModel = sessionModel;
                    }
                }
            }
        }
    };
}
