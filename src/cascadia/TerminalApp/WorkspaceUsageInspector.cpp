// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceUsageInspector.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <shlobj_core.h>
#include <unordered_map>
#include <unordered_set>
#include <wil/resource.h>
#include <winrt/Windows.Data.Json.h>

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        constexpr uint32_t IndexFormatVersion{ 1 };
        constexpr uint32_t ClaudeParserVersion{ 2 };
        constexpr uint32_t CodexParserVersion{ 2 };
        constexpr uint32_t AgyParserVersion{ 2 };
        constexpr uint32_t DshParserVersion{ 1 };
        constexpr uint64_t MaximumSaneTokenCount{ 1'000'000'000ull };
        constexpr int64_t HotFileGraceMs{ 2'000ll };
        constexpr int64_t IndexRetentionDays{ 35ll };
        constexpr int64_t ScanHorizonDays{ 30ll };
        constexpr size_t MaxIndexFileBytes{ 32u * 1024u * 1024u };

        std::mutex g_usageIndexMutex;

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

        std::wstring_view trimWhitespace(std::wstring_view text) noexcept
        {
            while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' || text.front() == L'\r' || text.front() == L'\n'))
            {
                text.remove_prefix(1);
            }
            while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n'))
            {
                text.remove_suffix(1);
            }
            return text;
        }

        bool equalsIgnoreCaseAscii(const std::wstring_view left, const std::wstring_view right) noexcept
        {
            if (left.size() != right.size())
            {
                return false;
            }
            for (size_t i = 0; i < left.size(); ++i)
            {
                auto a = left[i];
                auto b = right[i];
                if (a >= L'A' && a <= L'Z')
                {
                    a = static_cast<wchar_t>(a - L'A' + L'a');
                }
                if (b >= L'A' && b <= L'Z')
                {
                    b = static_cast<wchar_t>(b - L'A' + L'a');
                }
                if (a != b)
                {
                    return false;
                }
            }
            return true;
        }

        uint64_t saneTokenCount(const uint64_t value) noexcept
        {
            return value <= MaximumSaneTokenCount ? value : 0ull;
        }

        std::wstring prettyModelName(const std::wstring_view raw)
        {
            auto trimmed = trimWhitespace(raw);
            if (trimmed.empty())
            {
                return {};
            }
            if (trimmed.size() > 7 && equalsIgnoreCaseAscii(trimmed.substr(0, 7), L"models/"))
            {
                trimmed.remove_prefix(7);
            }
            return std::wstring{ trimmed };
        }

        int64_t daysFromCivil(int y, int m, int d) noexcept
        {
            y -= m <= 2;
            const int era = (y >= 0 ? y : y - 399) / 400;
            const unsigned yoe = static_cast<unsigned>(y - era * 400);
            const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
            const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
            return static_cast<int64_t>(era) * 146097ll + static_cast<int64_t>(doe) - 719468ll;
        }

        std::tm toLocalTm(const int64_t epochMs) noexcept
        {
            const std::time_t secs = static_cast<std::time_t>(epochMs / 1000ll);
            std::tm out{};
            localtime_s(&out, &secs);
            return out;
        }

        int64_t floorToLocalHourMs(const int64_t epochMs) noexcept
        {
            auto tmVal = toLocalTm(epochMs);
            tmVal.tm_min = 0;
            tmVal.tm_sec = 0;
            tmVal.tm_isdst = -1;
            const auto secs = std::mktime(&tmVal);
            return secs > 0 ? static_cast<int64_t>(secs) * 1000ll : (epochMs - (epochMs % 3'600'000ll));
        }

        int64_t startOfLocalDayMs(const int64_t epochMs) noexcept
        {
            auto tmVal = toLocalTm(epochMs);
            tmVal.tm_hour = 0;
            tmVal.tm_min = 0;
            tmVal.tm_sec = 0;
            tmVal.tm_isdst = -1;
            const auto secs = std::mktime(&tmVal);
            return secs > 0 ? static_cast<int64_t>(secs) * 1000ll : (epochMs - (epochMs % 86'400'000ll));
        }

        int64_t fileTimeToEpochMs(const std::filesystem::file_time_type ft) noexcept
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

        struct FileStamp
        {
            bool Exists{ false };
            int64_t MtimeMs{ 0 };
            uint64_t ByteLen{ 0 };

            bool operator==(const FileStamp& other) const noexcept = default;
        };

        FileStamp readFileStamp(const std::filesystem::path& path) noexcept
        {
            FileStamp stamp{};
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec) || ec)
            {
                return stamp;
            }
            const auto mtime = std::filesystem::last_write_time(path, ec);
            if (ec)
            {
                return stamp;
            }
            const auto size = std::filesystem::file_size(path, ec);
            if (ec)
            {
                return stamp;
            }
            stamp.Exists = true;
            stamp.MtimeMs = fileTimeToEpochMs(mtime);
            stamp.ByteLen = static_cast<uint64_t>(size);
            return stamp;
        }

        std::string wideToUtf8(const std::wstring_view text)
        {
            if (text.empty())
            {
                return {};
            }
            const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (len <= 0)
            {
                return {};
            }
            std::string out(static_cast<size_t>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len, nullptr, nullptr);
            return out;
        }

        std::wstring utf8ToWide(const std::string_view text)
        {
            if (text.empty())
            {
                return {};
            }
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (len <= 0)
            {
                return {};
            }
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
            return out;
        }

        std::string readWholeFileLimited(const std::filesystem::path& filePath, const size_t maxBytes)
        {
            std::ifstream input{ filePath, std::ios::binary | std::ios::ate };
            if (!input.is_open())
            {
                return {};
            }
            const auto fileSize = input.tellg();
            if (fileSize <= 0 || static_cast<uint64_t>(fileSize) > maxBytes)
            {
                return {};
            }
            input.seekg(0);
            std::string buffer(static_cast<size_t>(fileSize), '\0');
            input.read(buffer.data(), fileSize);
            buffer.resize(static_cast<size_t>(input.gcount()));
            return buffer;
        }

        int64_t readJsonTimestampMs(const winrt::Windows::Data::Json::JsonObject& obj,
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
                if (const auto parsed = WorkspaceUsageInspector::ParseIso8601TimestampMs(val.GetString()))
                {
                    return parsed.value();
                }
            }
            return fallbackMs;
        }

        uint64_t readJsonUInt64(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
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

        double readJsonDouble(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key, const double fallback = 0.0)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj.HasKey(key))
            {
                return fallback;
            }
            const auto val = obj.GetNamedValue(key);
            return val.ValueType() == JsonValueType::Number ? val.GetNumber() : fallback;
        }

        std::wstring readJsonString(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj.HasKey(key))
            {
                return {};
            }
            const auto val = obj.GetNamedValue(key);
            if (val.ValueType() == JsonValueType::String)
            {
                const auto s = val.GetString();
                return std::wstring{ s.c_str(), s.size() };
            }
            return {};
        }

        winrt::Windows::Data::Json::JsonObject tryGetJsonObject(const winrt::Windows::Data::Json::JsonObject& obj, const winrt::hstring& key)
        {
            using namespace winrt::Windows::Data::Json;
            if (!obj.HasKey(key))
            {
                return nullptr;
            }
            const auto val = obj.GetNamedValue(key);
            return val.ValueType() == JsonValueType::Object ? val.GetObject() : JsonObject{ nullptr };
        }

        // Compact per-turn or per-hour usage record stored inside the incremental file index.
        // Enforces the mutually-exclusive 4-part invariant:
        //   (InputTokens + CacheWriteTokens) + CacheReadTokens + OutputTokens + ReasoningTokens == TotalTokens
        struct IndexedUsageRecord
        {
            std::wstring DedupKey; // message.id (Claude) or response_id (Codex); empty for unkeyed/aggregated
            int64_t TsMs{ 0 };
            std::wstring Model;
            uint64_t InputTokens{ 0 };
            uint64_t CacheWriteTokens{ 0 };
            uint64_t CacheReadTokens{ 0 };
            uint64_t OutputTokens{ 0 };
            uint64_t ReasoningTokens{ 0 };
            uint64_t TotalTokens{ 0 };
            uint32_t Turns{ 1 };
        };

        struct IndexedRateLimits
        {
            int64_t UpdatedAtMs{ 0 };
            UsageRateLimitWindow Primary{};
            UsageRateLimitWindow Secondary{};
        };

        struct IndexedFileEntry
        {
            std::vector<FileStamp> Stamps;
            int64_t LatestMtimeMs{ 0 };
            bool HotOnLastScan{ false };
            std::wstring SessionKey;
            std::wstring LastModel;
            IndexedRateLimits RateLimits{};
            std::vector<IndexedUsageRecord> Records;
        };

        struct ProviderIndexSection
        {
            uint32_t ParserVersion{ 0 };
            std::map<std::wstring, IndexedFileEntry> Entries;
        };

        struct UsageDiskIndex
        {
            ProviderIndexSection Claude{ ClaudeParserVersion, {} };
            ProviderIndexSection Codex{ CodexParserVersion, {} };
            ProviderIndexSection Agy{ AgyParserVersion, {} };
            ProviderIndexSection Dsh{ DshParserVersion, {} };
        };

        // -----------------------------------------------------------------
        // Dynamic Windows system winsqlite3.dll loader (zero new deps)
        // -----------------------------------------------------------------
        struct sqlite3_handle;
        struct sqlite3_stmt_handle;

        constexpr int SQLITE_OK_CODE = 0;
        constexpr int SQLITE_BUSY_CODE = 5;
        constexpr int SQLITE_LOCKED_CODE = 6;
        constexpr int SQLITE_CORRUPT_CODE = 11;
        constexpr int SQLITE_ROW_CODE = 100;
        constexpr int SQLITE_DONE_CODE = 101;
        constexpr int SQLITE_OPEN_READONLY_FLAG = 0x00000001;
        constexpr int SQLITE_OPEN_URI_FLAG = 0x00000040;
        constexpr int SQLITE_OPEN_NOMUTEX_FLAG = 0x00008000;

        struct WinSqliteApi
        {
            using OpenV2Fn = int(WINAPI*)(const char*, sqlite3_handle**, int, const char*);
            using CloseV2Fn = int(WINAPI*)(sqlite3_handle*);
            using BusyTimeoutFn = int(WINAPI*)(sqlite3_handle*, int);
            using PrepareV2Fn = int(WINAPI*)(sqlite3_handle*, const char*, int, sqlite3_stmt_handle**, const char**);
            using StepFn = int(WINAPI*)(sqlite3_stmt_handle*);
            using FinalizeFn = int(WINAPI*)(sqlite3_stmt_handle*);
            using ColumnInt64Fn = int64_t(WINAPI*)(sqlite3_stmt_handle*, int);
            using ColumnBlobFn = const void*(WINAPI*)(sqlite3_stmt_handle*, int);
            using ColumnBytesFn = int(WINAPI*)(sqlite3_stmt_handle*, int);

            HMODULE Module{ nullptr };
            OpenV2Fn OpenV2{ nullptr };
            CloseV2Fn Close{ nullptr };
            BusyTimeoutFn BusyTimeout{ nullptr };
            PrepareV2Fn PrepareV2{ nullptr };
            StepFn Step{ nullptr };
            FinalizeFn Finalize{ nullptr };
            ColumnInt64Fn ColumnInt64{ nullptr };
            ColumnBlobFn ColumnBlob{ nullptr };
            ColumnBytesFn ColumnBytes{ nullptr };

            bool Available() const noexcept
            {
                return OpenV2 && Close && BusyTimeout && PrepareV2 && Step && Finalize && ColumnInt64 && ColumnBlob && ColumnBytes;
            }
        };

        const WinSqliteApi& getWinSqliteApi() noexcept
        {
            static const WinSqliteApi api = []() {
                WinSqliteApi loaded{};
                loaded.Module = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!loaded.Module)
                {
                    return loaded;
                }
                loaded.OpenV2 = reinterpret_cast<WinSqliteApi::OpenV2Fn>(GetProcAddress(loaded.Module, "sqlite3_open_v2"));
                loaded.Close = reinterpret_cast<WinSqliteApi::CloseV2Fn>(GetProcAddress(loaded.Module, "sqlite3_close_v2"));
                if (!loaded.Close)
                {
                    loaded.Close = reinterpret_cast<WinSqliteApi::CloseV2Fn>(GetProcAddress(loaded.Module, "sqlite3_close"));
                }
                loaded.BusyTimeout = reinterpret_cast<WinSqliteApi::BusyTimeoutFn>(GetProcAddress(loaded.Module, "sqlite3_busy_timeout"));
                loaded.PrepareV2 = reinterpret_cast<WinSqliteApi::PrepareV2Fn>(GetProcAddress(loaded.Module, "sqlite3_prepare_v2"));
                loaded.Step = reinterpret_cast<WinSqliteApi::StepFn>(GetProcAddress(loaded.Module, "sqlite3_step"));
                loaded.Finalize = reinterpret_cast<WinSqliteApi::FinalizeFn>(GetProcAddress(loaded.Module, "sqlite3_finalize"));
                loaded.ColumnInt64 = reinterpret_cast<WinSqliteApi::ColumnInt64Fn>(GetProcAddress(loaded.Module, "sqlite3_column_int64"));
                loaded.ColumnBlob = reinterpret_cast<WinSqliteApi::ColumnBlobFn>(GetProcAddress(loaded.Module, "sqlite3_column_blob"));
                loaded.ColumnBytes = reinterpret_cast<WinSqliteApi::ColumnBytesFn>(GetProcAddress(loaded.Module, "sqlite3_column_bytes"));
                return loaded;
            }();
            return api;
        }

        bool isSqliteRetryable(const int rc, const bool isImmutable) noexcept
        {
            return rc == SQLITE_BUSY_CODE ||
                   rc == SQLITE_LOCKED_CODE ||
                   (isImmutable && rc == SQLITE_CORRUPT_CODE);
        }

        bool hasActiveWalOrShm(const std::filesystem::path& dbPath) noexcept
        {
            auto check = [](const std::filesystem::path& p) noexcept {
                std::error_code ec;
                auto wal = p.native();
                wal.append(L"-wal");
                if (std::filesystem::is_regular_file(wal, ec) && !ec)
                {
                    const auto sz = std::filesystem::file_size(wal, ec);
                    if (!ec && sz > 0)
                    {
                        return true;
                    }
                }
                auto shm = p.native();
                shm.append(L"-shm");
                if (std::filesystem::exists(shm, ec) && !ec)
                {
                    return true;
                }
                return false;
            };
            return check(dbPath);
        }

        std::string encodeSqliteImmutableUri(const std::filesystem::path& dbPath)
        {
            std::error_code ec;
            const auto absPath = std::filesystem::absolute(dbPath, ec);
            const auto utf8 = wideToUtf8((ec ? dbPath : absPath).wstring());
            if (utf8.empty())
            {
                return {};
            }
            std::string normalized = utf8;
            std::replace(normalized.begin(), normalized.end(), '\\', '/');
            std::string uri = "file://";
            if (normalized.front() != '/')
            {
                uri.push_back('/');
            }
            static constexpr char hexDigits[] = "0123456789ABCDEF";
            for (const unsigned char ch : normalized)
            {
                const bool safe = (ch >= 'A' && ch <= 'Z') ||
                                  (ch >= 'a' && ch <= 'z') ||
                                  (ch >= '0' && ch <= '9') ||
                                  ch == '-' || ch == '_' || ch == '.' ||
                                  ch == '~' || ch == '/' || ch == ':';
                if (safe)
                {
                    uri.push_back(static_cast<char>(ch));
                }
                else
                {
                    uri.push_back('%');
                    uri.push_back(hexDigits[(ch >> 4) & 0xF]);
                    uri.push_back(hexDigits[ch & 0xF]);
                }
            }
            uri.append("?immutable=1");
            return uri;
        }

        // -----------------------------------------------------------------
        // Minimal protobuf wire decoder for Antigravity SQLite blobs
        // (matching VibeBar token_usage.rs)
        // -----------------------------------------------------------------
        struct ProtoField
        {
            uint64_t FieldNum{ 0 };
            bool IsBytes{ false };
            uint64_t Varint{ 0 };
            const uint8_t* Data{ nullptr };
            size_t Size{ 0 };
        };

        bool decodeVarint(const uint8_t* buf, const size_t len, size_t& offset, uint64_t& valueOut) noexcept
        {
            uint64_t res = 0;
            for (unsigned count = 0; count < 10; ++count)
            {
                if (offset >= len)
                {
                    return false;
                }
                const uint8_t b = buf[offset++];
                if (count == 9 && b > 1)
                {
                    return false;
                }
                res |= static_cast<uint64_t>(b & 0x7Fu) << (count * 7u);
                if ((b & 0x80u) == 0)
                {
                    valueOut = res;
                    return true;
                }
            }
            return false;
        }

        bool parseProtoFields(const uint8_t* buf, const size_t len, std::vector<ProtoField>& out)
        {
            out.clear();
            size_t offset = 0;
            while (offset < len)
            {
                uint64_t tag = 0;
                if (!decodeVarint(buf, len, offset, tag))
                {
                    return false;
                }
                const uint64_t fieldNum = tag >> 3u;
                const uint64_t wireType = tag & 7u;
                if (fieldNum == 0)
                {
                    return false;
                }
                if (wireType == 0)
                {
                    uint64_t v = 0;
                    if (!decodeVarint(buf, len, offset, v))
                    {
                        return false;
                    }
                    out.push_back({ fieldNum, false, v, nullptr, 0 });
                }
                else if (wireType == 2)
                {
                    uint64_t blen = 0;
                    if (!decodeVarint(buf, len, offset, blen) || blen > len - offset)
                    {
                        return false;
                    }
                    out.push_back({ fieldNum, true, 0, buf + offset, static_cast<size_t>(blen) });
                    offset += static_cast<size_t>(blen);
                }
                else if (wireType == 1)
                {
                    if (len - offset < 8)
                    {
                        return false;
                    }
                    offset += 8;
                }
                else if (wireType == 5)
                {
                    if (len - offset < 4)
                    {
                        return false;
                    }
                    offset += 4;
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        std::optional<uint64_t> findProtoVarint(const std::vector<ProtoField>& fields, const uint64_t num) noexcept
        {
            for (const auto& f : fields)
            {
                if (!f.IsBytes && f.FieldNum == num)
                {
                    return f.Varint;
                }
            }
            return std::nullopt;
        }

        const ProtoField* findProtoBytes(const std::vector<ProtoField>& fields, const uint64_t num) noexcept
        {
            for (const auto& f : fields)
            {
                if (f.IsBytes && f.FieldNum == num)
                {
                    return &f;
                }
            }
            return nullptr;
        }

        std::wstring resolveAntigravityModel(const std::vector<ProtoField>& inner)
        {
            std::wstring base;
            if (const auto* f19 = findProtoBytes(inner, 19))
            {
                base = std::wstring{ trimWhitespace(utf8ToWide({ reinterpret_cast<const char*>(f19->Data), f19->Size })) };
            }
            std::wstring tiered;
            if (const auto* f21 = findProtoBytes(inner, 21))
            {
                tiered = std::wstring{ trimWhitespace(utf8ToWide({ reinterpret_cast<const char*>(f21->Data), f21->Size })) };
            }

            std::wstring orchestratorMapped;
            const auto baseLower = toLowerAscii(base);
            if (baseLower == L"gemini-pro-orchestrator")
            {
                orchestratorMapped = L"gemini-4-carbon";
            }
            else if (baseLower == L"gemini-pro-orchestrator-argon" || baseLower == L"gemini-pro-orchestrator-g1-pro")
            {
                orchestratorMapped = L"gemini-4-argon";
            }
            else if (baseLower == L"gemini-pro-orchestrator-neon")
            {
                orchestratorMapped = L"gemini-4-neon";
            }
            else if (baseLower == L"gemini-flash-worker-agy")
            {
                orchestratorMapped = L"gemini-4-hydrogen";
            }

            if (!tiered.empty() && !equalsIgnoreCaseAscii(tiered, L"unknown"))
            {
                const auto tieredLower = toLowerAscii(tiered);
                const bool isGenericOrchestrator = !orchestratorMapped.empty() &&
                                                   (tieredLower.find(L"orchestrator") != std::wstring::npos ||
                                                    tieredLower == L"gemini-flash" ||
                                                    tieredLower == L"gemini-flash-worker-agy");
                if (!isGenericOrchestrator)
                {
                    return prettyModelName(tiered);
                }
            }
            if (!orchestratorMapped.empty())
            {
                return orchestratorMapped;
            }
            if (!base.empty() && !equalsIgnoreCaseAscii(base, L"unknown"))
            {
                return prettyModelName(base);
            }
            return {};
        }

        struct AgyStepUsageRaw
        {
            uint64_t PromptInput{ 0 };
            uint64_t CacheWrite{ 0 };
            uint64_t CacheRead{ 0 };
            uint64_t BilledOutput{ 0 };
            std::optional<uint64_t> VisibleOutput;
            uint64_t Thinking{ 0 };
        };

        // Antigravity protobuf StepUsage:
        //   tag 1: Model Enum ID (INTENTIONALLY IGNORED!)
        //   tag 2: fresh prompt input tokens
        //   tag 3: billed total output tokens (fallback when tag 10 absent)
        //   tag 4: cache write tokens
        //   tag 5: cache read tokens
        //   tag 9: thinking / reasoning output tokens
        //   tag 10: visible response output tokens
        std::optional<AgyStepUsageRaw> parseAntigravityStepUsage(const uint8_t* data, const size_t size)
        {
            std::vector<ProtoField> fields;
            if (!parseProtoFields(data, size, fields))
            {
                return std::nullopt;
            }
            const auto safeOpt = [](const std::optional<uint64_t> v) noexcept -> std::optional<uint64_t> {
                return (v && *v <= MaximumSaneTokenCount) ? v : std::nullopt;
            };
            const auto promptIn = safeOpt(findProtoVarint(fields, 2));
            const auto billedOut = safeOpt(findProtoVarint(fields, 3));
            const auto cacheWrite = safeOpt(findProtoVarint(fields, 4));
            const auto cacheRead = safeOpt(findProtoVarint(fields, 5));
            const auto thinking = safeOpt(findProtoVarint(fields, 9));
            const auto visOut = safeOpt(findProtoVarint(fields, 10));

            if (!promptIn && !billedOut && !cacheWrite && !cacheRead && !thinking && !visOut)
            {
                return std::nullopt;
            }

            AgyStepUsageRaw raw{};
            raw.PromptInput = promptIn.value_or(0);
            raw.CacheWrite = cacheWrite.value_or(0);
            raw.CacheRead = cacheRead.value_or(0);
            raw.BilledOutput = billedOut.value_or(0);
            raw.VisibleOutput = visOut;
            raw.Thinking = thinking.value_or(0);
            return raw;
        }

        std::optional<IndexedUsageRecord> buildAntigravityRecord(const AgyStepUsageRaw& raw,
                                                                 const int64_t tsMs,
                                                                 const std::wstring& model)
        {
            uint64_t visibleOutput = 0;
            uint64_t reasoning = 0;
            if (raw.VisibleOutput.has_value())
            {
                visibleOutput = raw.VisibleOutput.value();
                reasoning = raw.Thinking;
            }
            else
            {
                reasoning = std::min(raw.Thinking, raw.BilledOutput);
                visibleOutput = raw.BilledOutput - reasoning;
            }
            const uint64_t total = raw.PromptInput + raw.CacheWrite + raw.CacheRead + visibleOutput + reasoning;
            if (total == 0)
            {
                return std::nullopt;
            }
            IndexedUsageRecord rec{};
            rec.TsMs = tsMs;
            rec.Model = model.empty() ? std::wstring{ L"antigravity" } : model;
            rec.InputTokens = raw.PromptInput;
            rec.CacheWriteTokens = raw.CacheWrite;
            rec.CacheReadTokens = raw.CacheRead;
            rec.OutputTokens = visibleOutput;
            rec.ReasoningTokens = reasoning;
            rec.TotalTokens = total;
            rec.Turns = 1;
            return rec;
        }

        std::optional<int64_t> parseProtoTimestampMs(const uint8_t* data, const size_t size)
        {
            std::vector<ProtoField> fields;
            if (!parseProtoFields(data, size, fields))
            {
                return std::nullopt;
            }
            const auto secs = findProtoVarint(fields, 1);
            if (!secs || *secs == 0 || *secs > 10'000'000'000ull)
            {
                return std::nullopt;
            }
            const auto nanos = std::min<uint64_t>(findProtoVarint(fields, 2).value_or(0), 999'999'999ull);
            return static_cast<int64_t>(*secs) * 1000ll + static_cast<int64_t>(nanos / 1'000'000ull);
        }

        struct AgyGenMetaRow
        {
            std::wstring Model;
            std::optional<int64_t> LastStepIndex;
            std::optional<AgyStepUsageRaw> Usage;
        };

        enum class SqliteReadOutcome
        {
            SuccessWithSteps,
            SuccessNoSteps,
            RetryableError,
            FatalError,
        };

        SqliteReadOutcome readAntigravitySqliteConn(const WinSqliteApi& api,
                                                    sqlite3_handle* db,
                                                    const bool isImmutable,
                                                    const std::wstring_view sessionUuid,
                                                    const int64_t retentionCutoffMs,
                                                    std::unordered_map<int64_t, AgyGenMetaRow>& genMetaByStepOut,
                                                    std::vector<IndexedUsageRecord>& stepRecordsOut,
                                                    std::wstring& lastModelOut)
        {
            std::unordered_map<int64_t, std::wstring> genModels;
            genMetaByStepOut.clear();
            stepRecordsOut.clear();

            // 1. Read gen_metadata (model names + legacy step fallback usage)
            {
                sqlite3_stmt_handle* stmt = nullptr;
                const int prepRc = api.PrepareV2(db, "SELECT idx, data FROM gen_metadata ORDER BY idx", -1, &stmt, nullptr);
                if (prepRc == SQLITE_OK_CODE && stmt)
                {
                    const auto finalize = wil::scope_exit([&]() noexcept { api.Finalize(stmt); });
                    while (true)
                    {
                        const int rc = api.Step(stmt);
                        if (rc == SQLITE_ROW_CODE)
                        {
                            const int64_t idx = api.ColumnInt64(stmt, 0);
                            const auto* blob = static_cast<const uint8_t*>(api.ColumnBlob(stmt, 1));
                            const int blobLen = api.ColumnBytes(stmt, 1);
                            if (!blob || blobLen <= 0)
                            {
                                continue;
                            }
                            std::vector<ProtoField> root;
                            if (!parseProtoFields(blob, static_cast<size_t>(blobLen), root))
                            {
                                continue;
                            }
                            const auto* f1 = findProtoBytes(root, 1);
                            if (!f1)
                            {
                                continue;
                            }
                            std::vector<ProtoField> inner;
                            if (!parseProtoFields(f1->Data, f1->Size, inner))
                            {
                                continue;
                            }
                            AgyGenMetaRow row{};
                            row.Model = resolveAntigravityModel(inner);
                            if (!row.Model.empty())
                            {
                                genModels[idx] = row.Model;
                            }
                            for (const auto& f : inner)
                            {
                                if (f.IsBytes && f.FieldNum == 20)
                                {
                                    std::vector<ProtoField> kv;
                                    if (parseProtoFields(f.Data, f.Size, kv))
                                    {
                                        const auto* k = findProtoBytes(kv, 1);
                                        const auto* v = findProtoBytes(kv, 2);
                                        if (k && v && k->Size == 15 && std::memcmp(k->Data, "last_step_index", 15) == 0)
                                        {
                                            try
                                            {
                                                const std::string valStr(reinterpret_cast<const char*>(v->Data), v->Size);
                                                row.LastStepIndex = std::stoll(valStr);
                                            }
                                            catch (...)
                                            {
                                            }
                                        }
                                    }
                                }
                            }
                            if (const auto* f4 = findProtoBytes(inner, 4))
                            {
                                row.Usage = parseAntigravityStepUsage(f4->Data, f4->Size);
                            }
                            if (row.Usage.has_value() && row.LastStepIndex.has_value())
                            {
                                genMetaByStepOut[row.LastStepIndex.value() + 1] = std::move(row);
                            }
                        }
                        else if (rc == SQLITE_DONE_CODE)
                        {
                            break;
                        }
                        else if (isSqliteRetryable(rc, isImmutable))
                        {
                            return SqliteReadOutcome::RetryableError;
                        }
                        else
                        {
                            break;
                        }
                    }
                }
                else if (isSqliteRetryable(prepRc, isImmutable))
                {
                    return SqliteReadOutcome::RetryableError;
                }
            }

            // 2. Primary path: completed planner steps from `steps` table
            sqlite3_stmt_handle* stmt = nullptr;
            const int prepRc = api.PrepareV2(db, "SELECT metadata FROM steps WHERE step_type=15 AND status=3 ORDER BY idx", -1, &stmt, nullptr);
            if (prepRc != SQLITE_OK_CODE || !stmt)
            {
                return isSqliteRetryable(prepRc, isImmutable) ? SqliteReadOutcome::RetryableError : SqliteReadOutcome::SuccessNoSteps;
            }
            const auto finalize = wil::scope_exit([&]() noexcept { api.Finalize(stmt); });

            bool sawAnyStepUsage = false;
            std::wstring currentModel = lastModelOut.empty() ? std::wstring{ L"antigravity" } : lastModelOut;

            while (true)
            {
                const int rc = api.Step(stmt);
                if (rc == SQLITE_DONE_CODE)
                {
                    break;
                }
                if (rc != SQLITE_ROW_CODE)
                {
                    if (isSqliteRetryable(rc, isImmutable))
                    {
                        return SqliteReadOutcome::RetryableError;
                    }
                    break;
                }

                const auto* blob = static_cast<const uint8_t*>(api.ColumnBlob(stmt, 0));
                const int blobLen = api.ColumnBytes(stmt, 0);
                if (!blob || blobLen <= 0)
                {
                    continue;
                }
                std::vector<ProtoField> meta;
                if (!parseProtoFields(blob, static_cast<size_t>(blobLen), meta))
                {
                    continue;
                }
                const auto* usageField = findProtoBytes(meta, 9);
                if (!usageField)
                {
                    continue;
                }
                const auto parsedUsage = parseAntigravityStepUsage(usageField->Data, usageField->Size);
                if (!parsedUsage.has_value())
                {
                    continue;
                }
                sawAnyStepUsage = true;

                // Skip forked steps replayed from another session, and join gen_metadata for model attribution.
                std::wstring stepModel;
                if (const auto* genRefField = findProtoBytes(meta, 20))
                {
                    std::vector<ProtoField> genRef;
                    if (parseProtoFields(genRefField->Data, genRefField->Size, genRef))
                    {
                        if (const auto* srcField = findProtoBytes(genRef, 4))
                        {
                            const auto src = trimWhitespace(utf8ToWide({ reinterpret_cast<const char*>(srcField->Data), srcField->Size }));
                            if (!src.empty() && !equalsIgnoreCaseAscii(src, sessionUuid))
                            {
                                continue;
                            }
                        }
                        // Protobuf v3 omits scalar fields equal to default 0 -> absent tag 3 means gen_idx == 0.
                        const auto genIdx = static_cast<int64_t>(findProtoVarint(genRef, 3).value_or(0));
                        if (const auto it = genModels.find(genIdx); it != genModels.end())
                        {
                            stepModel = it->second;
                        }
                    }
                }
                if (!stepModel.empty())
                {
                    currentModel = stepModel;
                }

                const auto* tsField = findProtoBytes(meta, 1);
                if (!tsField)
                {
                    continue;
                }
                const auto tsMs = parseProtoTimestampMs(tsField->Data, tsField->Size);
                if (!tsMs.has_value() || tsMs.value() < retentionCutoffMs)
                {
                    continue;
                }
                if (auto rec = buildAntigravityRecord(*parsedUsage, tsMs.value(), currentModel))
                {
                    stepRecordsOut.emplace_back(std::move(*rec));
                }
            }

            if (!currentModel.empty() && currentModel != L"antigravity")
            {
                lastModelOut = currentModel;
            }
            return sawAnyStepUsage ? SqliteReadOutcome::SuccessWithSteps : SqliteReadOutcome::SuccessNoSteps;
        }

        // Compact unkeyed records within a single file by (localHourStartMs, model) so cached
        // entries stay tiny while preserving exact 24h hourly & 7d/30d daily bucket fidelity.
        void appendCompactedUnkeyed(std::vector<IndexedUsageRecord>& out,
                                    std::unordered_map<std::wstring, size_t>& bucketIndex,
                                    const IndexedUsageRecord& rec)
        {
            const int64_t hourMs = floorToLocalHourMs(rec.TsMs);
            const auto key = std::to_wstring(hourMs) + L"|" + rec.Model;
            if (const auto it = bucketIndex.find(key); it != bucketIndex.end())
            {
                auto& dst = out[it->second];
                dst.TsMs = std::max(dst.TsMs, rec.TsMs);
                dst.InputTokens += rec.InputTokens;
                dst.CacheWriteTokens += rec.CacheWriteTokens;
                dst.CacheReadTokens += rec.CacheReadTokens;
                dst.OutputTokens += rec.OutputTokens;
                dst.ReasoningTokens += rec.ReasoningTokens;
                dst.TotalTokens += rec.TotalTokens;
                dst.Turns += rec.Turns;
            }
            else
            {
                bucketIndex.emplace(key, out.size());
                out.push_back(rec);
            }
        }

        // -----------------------------------------------------------------
        // Claude Code endpoint detection & accurate streaming parser
        // -----------------------------------------------------------------
        struct ClaudeEndpointInfo
        {
            std::wstring DefaultModel;
            std::wstring EndpointLabel;
            std::wstring BaseUrlHost;
            bool IsThirdParty{ false };
        };

        std::wstring extractUrlHost(const std::wstring_view rawUrl)
        {
            const auto trimmed = trimWhitespace(rawUrl);
            const auto schemePos = trimmed.find(L"://");
            const auto start = schemePos == std::wstring_view::npos ? size_t{ 0 } : schemePos + 3;
            if (start >= trimmed.size())
            {
                return {};
            }
            auto rest = trimmed.substr(start);
            if (const auto slash = rest.find(L'/'); slash != std::wstring_view::npos)
            {
                rest = rest.substr(0, slash);
            }
            if (const auto at = rest.rfind(L'@'); at != std::wstring_view::npos)
            {
                rest = rest.substr(at + 1);
            }
            if (!rest.empty() && rest.front() != L'[')
            {
                if (const auto colon = rest.find(L':'); colon != std::wstring_view::npos)
                {
                    rest = rest.substr(0, colon);
                }
            }
            return toLowerAscii(rest);
        }

        std::wstring friendlyEndpointLabelFromHost(const std::wstring_view hostLower)
        {
            if (hostLower.find(L"deepseek") != std::wstring_view::npos)
            {
                return L"DeepSeek";
            }
            if (hostLower.find(L"openrouter") != std::wstring_view::npos)
            {
                return L"OpenRouter";
            }
            if (hostLower.find(L"bigmodel") != std::wstring_view::npos || hostLower.find(L"zhipu") != std::wstring_view::npos)
            {
                return L"Zhipu";
            }
            if (hostLower.find(L"moonshot") != std::wstring_view::npos || hostLower.find(L"kimi") != std::wstring_view::npos)
            {
                return L"Kimi";
            }
            if (hostLower.find(L"siliconflow") != std::wstring_view::npos)
            {
                return L"SiliconFlow";
            }
            if (hostLower.find(L"minimax") != std::wstring_view::npos)
            {
                return L"MiniMax";
            }
            if (hostLower.find(L"dashscope") != std::wstring_view::npos || hostLower.find(L"aliyuncs") != std::wstring_view::npos)
            {
                return L"Qwen";
            }
            if (hostLower.find(L"volces") != std::wstring_view::npos || hostLower.find(L"ark") != std::wstring_view::npos)
            {
                return L"Volcengine";
            }
            return std::wstring{ hostLower };
        }

        ClaudeEndpointInfo readClaudeSettingsInfo(const std::filesystem::path& claudeDir)
        {
            using namespace winrt::Windows::Data::Json;
            ClaudeEndpointInfo info{};
            const auto raw = readWholeFileLimited(claudeDir / L"settings.json", 256 * 1024);
            if (raw.empty())
            {
                return info;
            }
            JsonObject obj{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(raw), obj) || !obj)
            {
                return info;
            }

            std::wstring baseUrl;
            if (const auto envObj = tryGetJsonObject(obj, L"env"))
            {
                info.DefaultModel = readJsonString(envObj, L"ANTHROPIC_MODEL");
                baseUrl = readJsonString(envObj, L"ANTHROPIC_BASE_URL");
            }
            if (info.DefaultModel.empty())
            {
                info.DefaultModel = readJsonString(obj, L"model");
            }
            if (baseUrl.empty())
            {
                baseUrl = readJsonString(obj, L"apiBaseUrl");
            }

            if (!baseUrl.empty())
            {
                const auto host = extractUrlHost(baseUrl);
                if (!host.empty() && host != L"api.anthropic.com" && !host.ends_with(L".anthropic.com"))
                {
                    info.IsThirdParty = true;
                    info.BaseUrlHost = host;
                    info.EndpointLabel = friendlyEndpointLabelFromHost(host);
                }
            }
            return info;
        }

        bool claudeRecordWins(const IndexedUsageRecord& candidate, const IndexedUsageRecord& existing) noexcept
        {
            const auto candOut = candidate.OutputTokens + candidate.ReasoningTokens;
            const auto existOut = existing.OutputTokens + existing.ReasoningTokens;
            return candOut > existOut || (candOut == existOut && candidate.TotalTokens > existing.TotalTokens);
        }

        std::wstring claudeSessionKey(const std::filesystem::path& filePath)
        {
            auto cur = filePath.parent_path();
            while (!cur.empty() && cur != cur.parent_path())
            {
                if (equalsIgnoreCaseAscii(cur.filename().wstring(), L"subagents"))
                {
                    const auto parent = cur.parent_path();
                    if (!parent.empty())
                    {
                        return toLowerAscii(parent.wstring());
                    }
                }
                cur = cur.parent_path();
            }
            auto withoutExt = filePath;
            withoutExt.replace_extension();
            return toLowerAscii(withoutExt.wstring());
        }

        IndexedFileEntry parseClaudeFile(const std::filesystem::path& filePath,
                                         const FileStamp& stamp,
                                         const int64_t scanStartedMs,
                                         const int64_t retentionCutoffMs,
                                         const std::wstring& defaultModel)
        {
            using namespace winrt::Windows::Data::Json;
            IndexedFileEntry entry{};
            entry.Stamps = { stamp };
            entry.LatestMtimeMs = stamp.MtimeMs;
            entry.HotOnLastScan = (scanStartedMs - stamp.MtimeMs) <= HotFileGraceMs;
            entry.SessionKey = claudeSessionKey(filePath);
            entry.LastModel = defaultModel;

            std::ifstream input{ filePath, std::ios::binary };
            if (!input.is_open())
            {
                return entry;
            }

            std::unordered_map<std::wstring, size_t> keyedIdx;
            std::unordered_map<std::wstring, size_t> unkeyedIdx;
            std::string line;
            std::wstring sessionModel = defaultModel;

            while (std::getline(input, line))
            {
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                if (line.empty() || line.find("\"usage\"") == std::string::npos)
                {
                    continue;
                }

                JsonObject obj{ nullptr };
                if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                {
                    continue;
                }
                const auto kind = readJsonString(obj, L"type");
                if (!kind.empty() && !equalsIgnoreCaseAscii(kind, L"assistant"))
                {
                    continue;
                }

                const auto msg = tryGetJsonObject(obj, L"message");
                if (!msg)
                {
                    continue;
                }
                const auto usage = tryGetJsonObject(msg, L"usage");
                if (!usage)
                {
                    continue;
                }

                const auto rawMsgModel = std::wstring{ trimWhitespace(readJsonString(msg, L"model")) };
                if (equalsIgnoreCaseAscii(rawMsgModel, L"<synthetic>"))
                {
                    continue;
                }
                const auto rawReqModel = std::wstring{ trimWhitespace(readJsonString(obj, L"requested_model")) };
                if (rawMsgModel.empty() && equalsIgnoreCaseAscii(rawReqModel, L"<synthetic>"))
                {
                    continue;
                }

                if (!rawMsgModel.empty())
                {
                    sessionModel = prettyModelName(rawMsgModel);
                }
                else if (!rawReqModel.empty())
                {
                    sessionModel = prettyModelName(rawReqModel);
                }
                const auto model = sessionModel.empty() ? std::wstring{ L"claude" } : sessionModel;

                const int64_t tsMs = readJsonTimestampMs(obj, L"timestamp", stamp.MtimeMs);
                if (tsMs < retentionCutoffMs)
                {
                    continue;
                }

                const uint64_t rawInput = saneTokenCount(readJsonUInt64(usage, L"input_tokens"));
                const uint64_t cacheWrite = saneTokenCount(readJsonUInt64(usage, L"cache_creation_input_tokens"));
                const uint64_t cacheRead = saneTokenCount(readJsonUInt64(usage, L"cache_read_input_tokens"));
                const uint64_t rawOutput = saneTokenCount(readJsonUInt64(usage, L"output_tokens"));
                uint64_t rawThinking = 0;
                if (const auto details = tryGetJsonObject(usage, L"output_tokens_details"))
                {
                    rawThinking = saneTokenCount(readJsonUInt64(details, L"thinking_tokens"));
                }
                const uint64_t reasoning = std::min(rawThinking, rawOutput);
                const uint64_t visibleOutput = rawOutput - reasoning;
                const uint64_t total = rawInput + cacheWrite + cacheRead + visibleOutput + reasoning;
                if (total == 0)
                {
                    continue;
                }

                const auto msgId = std::wstring{ trimWhitespace(readJsonString(msg, L"id")) };
                IndexedUsageRecord rec{};
                rec.DedupKey = msgId;
                rec.TsMs = tsMs;
                rec.Model = model;
                rec.InputTokens = rawInput;
                rec.CacheWriteTokens = cacheWrite;
                rec.CacheReadTokens = cacheRead;
                rec.OutputTokens = visibleOutput;
                rec.ReasoningTokens = reasoning;
                rec.TotalTokens = total;
                rec.Turns = 1;

                if (!msgId.empty())
                {
                    if (const auto it = keyedIdx.find(msgId); it != keyedIdx.end())
                    {
                        if (claudeRecordWins(rec, entry.Records[it->second]))
                        {
                            entry.Records[it->second] = std::move(rec);
                        }
                    }
                    else
                    {
                        keyedIdx.emplace(msgId, entry.Records.size());
                        entry.Records.emplace_back(std::move(rec));
                    }
                }
                else
                {
                    appendCompactedUnkeyed(entry.Records, unkeyedIdx, rec);
                }
            }

            if (!sessionModel.empty())
            {
                entry.LastModel = sessionModel;
            }
            return entry;
        }

        // -----------------------------------------------------------------
        // Codex accurate streaming parser (matching VibeBar codex_quota.rs)
        // -----------------------------------------------------------------
        struct CodexRawTuple
        {
            uint64_t Input{ 0 };
            uint64_t Cached{ 0 };
            uint64_t CacheWrite{ 0 };
            uint64_t Output{ 0 };
            uint64_t Reasoning{ 0 };
            uint64_t Total{ 0 };

            bool operator==(const CodexRawTuple& other) const noexcept = default;

            bool IsZero() const noexcept
            {
                return Input == 0 && Cached == 0 && CacheWrite == 0 && Output == 0 && Reasoning == 0 && Total == 0;
            }

            bool MatchesCore(const CodexRawTuple& other) const noexcept
            {
                return Input == other.Input &&
                       Cached == other.Cached &&
                       Output == other.Output &&
                       Reasoning == other.Reasoning;
            }

            CodexRawTuple DeltaFrom(const std::optional<CodexRawTuple>& prev) const noexcept
            {
                if (!prev.has_value())
                {
                    return *this;
                }
                const auto sub = [](const uint64_t a, const uint64_t b) noexcept {
                    return a > b ? (a - b) : 0ull;
                };
                return {
                    sub(Input, prev->Input),
                    sub(Cached, prev->Cached),
                    sub(CacheWrite, prev->CacheWrite),
                    sub(Output, prev->Output),
                    sub(Reasoning, prev->Reasoning),
                    sub(Total, prev->Total),
                };
            }

            void MergeHighWater(const CodexRawTuple& other) noexcept
            {
                Input = std::max(Input, other.Input);
                Cached = std::max(Cached, other.Cached);
                CacheWrite = std::max(CacheWrite, other.CacheWrite);
                Output = std::max(Output, other.Output);
                Reasoning = std::max(Reasoning, other.Reasoning);
                Total = std::max(Total, other.Total);
            }
        };

        std::optional<CodexRawTuple> parseCodexRawUsage(const winrt::Windows::Data::Json::JsonObject& usage)
        {
            if (!usage)
            {
                return std::nullopt;
            }
            CodexRawTuple t{};
            t.Input = readJsonUInt64(usage, L"input_tokens");
            t.Cached = usage.HasKey(L"cached_input_tokens") ?
                           readJsonUInt64(usage, L"cached_input_tokens") :
                           readJsonUInt64(usage, L"cache_read_input_tokens");
            t.CacheWrite = readJsonUInt64(usage, L"cache_write_input_tokens");
            t.Output = readJsonUInt64(usage, L"output_tokens");
            t.Reasoning = readJsonUInt64(usage, L"reasoning_output_tokens");
            t.Total = readJsonUInt64(usage, L"total_tokens");
            return t;
        }

        std::optional<IndexedUsageRecord> normalizeCodexUsage(const CodexRawTuple& raw,
                                                              const int64_t tsMs,
                                                              const std::wstring& model,
                                                              const std::wstring& responseId)
        {
            const uint64_t rawInput = saneTokenCount(raw.Input);
            const uint64_t cached = std::min(saneTokenCount(raw.Cached), rawInput);
            const uint64_t rawCacheWrite = saneTokenCount(raw.CacheWrite);
            const uint64_t rawOutput = saneTokenCount(raw.Output);
            const uint64_t reasoning = std::min(saneTokenCount(raw.Reasoning), rawOutput);
            const uint64_t visibleOutput = rawOutput - reasoning;
            const uint64_t reportedTotal = saneTokenCount(raw.Total);

            // In Codex JSONL, input_tokens ALREADY includes cached_input_tokens.
            const uint64_t baseUncached = rawInput - cached;
            const bool addCacheWrite = rawCacheWrite > 0 &&
                                       reportedTotal > 0 &&
                                       rawInput + rawOutput < reportedTotal &&
                                       rawInput + rawCacheWrite + rawOutput == reportedTotal;
            const uint64_t cacheWrite = addCacheWrite ? rawCacheWrite : 0ull;

            const uint64_t total = baseUncached + cacheWrite + cached + visibleOutput + reasoning;
            if (total == 0)
            {
                return std::nullopt;
            }

            IndexedUsageRecord rec{};
            rec.DedupKey = responseId;
            rec.TsMs = tsMs;
            rec.Model = model.empty() ? std::wstring{ L"codex" } : model;
            rec.InputTokens = baseUncached;
            rec.CacheWriteTokens = cacheWrite;
            rec.CacheReadTokens = cached;
            rec.OutputTokens = visibleOutput;
            rec.ReasoningTokens = reasoning;
            rec.TotalTokens = total;
            rec.Turns = 1;
            return rec;
        }

        UsageRateLimitWindow parseCodexRateLimitWindow(const winrt::Windows::Data::Json::JsonObject& limitsObj,
                                                       const winrt::hstring& key)
        {
            UsageRateLimitWindow w{};
            const auto raw = tryGetJsonObject(limitsObj, key);
            if (!raw)
            {
                return w;
            }
            w.Valid = true;
            if (raw.HasKey(L"used_percent"))
            {
                w.UsedPercent = readJsonDouble(raw, L"used_percent", 0.0);
            }
            else if (raw.HasKey(L"usedPercent"))
            {
                w.UsedPercent = readJsonDouble(raw, L"usedPercent", 0.0);
            }
            if (raw.HasKey(L"window_minutes"))
            {
                w.WindowMinutes = static_cast<uint32_t>(readJsonUInt64(raw, L"window_minutes"));
            }
            else if (raw.HasKey(L"windowDurationMins"))
            {
                w.WindowMinutes = static_cast<uint32_t>(readJsonUInt64(raw, L"windowDurationMins"));
            }
            w.ResetsAtMs = readJsonTimestampMs(raw, L"resets_at", readJsonTimestampMs(raw, L"resetsAt", 0));
            return w;
        }

        std::wstring readCodexDefaultModel(const std::filesystem::path& codexDir)
        {
            const auto raw = readWholeFileLimited(codexDir / L"config.toml", 64 * 1024);
            if (raw.empty())
            {
                return {};
            }
            size_t pos = 0;
            while (pos < raw.size())
            {
                const auto nl = raw.find('\n', pos);
                const auto end = nl == std::string::npos ? raw.size() : nl;
                const std::string_view line{ raw.data() + pos, end - pos };
                pos = nl == std::string::npos ? raw.size() : nl + 1;

                const auto trimmed = line.find_first_not_of(" \t\r");
                if (trimmed == std::string_view::npos)
                {
                    continue;
                }
                if (line[trimmed] == '[')
                {
                    break;
                }
                if (line.substr(trimmed).starts_with("model"))
                {
                    const auto afterKey = trimmed + 5;
                    if (afterKey < line.size() && line[afterKey] != ' ' && line[afterKey] != '\t' && line[afterKey] != '=')
                    {
                        continue;
                    }
                    const auto eq = line.find('=', afterKey);
                    const auto q1 = eq != std::string_view::npos ? line.find('"', eq) : std::string_view::npos;
                    const auto q2 = q1 != std::string_view::npos ? line.find('"', q1 + 1) : std::string_view::npos;
                    if (q2 != std::string_view::npos && q2 > q1 + 1)
                    {
                        return prettyModelName(utf8ToWide(line.substr(q1 + 1, q2 - q1 - 1)));
                    }
                }
            }
            return {};
        }

        IndexedFileEntry parseCodexFile(const std::filesystem::path& filePath,
                                        const FileStamp& stamp,
                                        const int64_t scanStartedMs,
                                        const int64_t retentionCutoffMs,
                                        const std::wstring& defaultModel)
        {
            using namespace winrt::Windows::Data::Json;
            IndexedFileEntry entry{};
            entry.Stamps = { stamp };
            entry.LatestMtimeMs = stamp.MtimeMs;
            entry.HotOnLastScan = (scanStartedMs - stamp.MtimeMs) <= HotFileGraceMs;
            entry.SessionKey = toLowerAscii(filePath.wstring());
            entry.LastModel = defaultModel;

            std::ifstream input{ filePath, std::ios::binary };
            if (!input.is_open())
            {
                return entry;
            }

            struct PendingUsage
            {
                int64_t TsMs{ 0 };
                std::wstring Model;
                CodexRawTuple Raw{};
                std::wstring ResponseId;
            };
            using SnapshotSig = std::pair<std::optional<CodexRawTuple>, std::optional<CodexRawTuple>>;

            std::wstring currentModel = defaultModel.empty() ? std::wstring{ L"codex" } : defaultModel;
            std::wstring metaThreadId;
            std::optional<CodexRawTuple> totalHighWater;
            std::unordered_map<std::wstring, SnapshotSig> lastSigBySource;
            std::optional<SnapshotSig> previousSig;
            std::optional<PendingUsage> pendingUsage;
            std::optional<CodexRawTuple> skipNextMatchingLast;
            std::unordered_set<std::wstring> localSeenResponseIds;
            std::unordered_map<std::wstring, size_t> unkeyedIdx;

            auto emitRecord = [&](const CodexRawTuple& rawTuple, const int64_t tsMs, const std::wstring& model, const std::wstring& respId) {
                if (tsMs < retentionCutoffMs)
                {
                    return;
                }
                if (auto rec = normalizeCodexUsage(rawTuple, tsMs, model, respId))
                {
                    if (!rec->DedupKey.empty())
                    {
                        entry.Records.emplace_back(std::move(*rec));
                    }
                    else
                    {
                        appendCompactedUnkeyed(entry.Records, unkeyedIdx, *rec);
                    }
                }
            };

            auto flushPending = [&]() {
                if (pendingUsage.has_value())
                {
                    const auto p = std::move(*pendingUsage);
                    pendingUsage.reset();
                    emitRecord(p.Raw, p.TsMs, p.Model, p.ResponseId);
                }
            };

            std::string line;
            while (std::getline(input, line))
            {
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                if (line.empty())
                {
                    continue;
                }
                // Fast substring pre-filter skips huge tool outputs & message payloads.
                if (line.find("\"turn_context\"") == std::string::npos &&
                    line.find("\"token_usage_record\"") == std::string::npos &&
                    line.find("\"token_count\"") == std::string::npos &&
                    line.find("\"thread_settings_applied\"") == std::string::npos &&
                    line.find("\"session_meta\"") == std::string::npos &&
                    line.find("\"rate_limits\"") == std::string::npos)
                {
                    continue;
                }

                JsonObject obj{ nullptr };
                if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                {
                    continue;
                }
                const auto topType = readJsonString(obj, L"type");
                const auto payload = tryGetJsonObject(obj, L"payload");
                if (!payload)
                {
                    continue;
                }

                if (topType == L"session_meta")
                {
                    if (metaThreadId.empty())
                    {
                        metaThreadId = std::wstring{ trimWhitespace(readJsonString(payload, L"id")) };
                        if (metaThreadId.empty())
                        {
                            metaThreadId = std::wstring{ trimWhitespace(readJsonString(payload, L"thread_id")) };
                        }
                        if (metaThreadId.empty())
                        {
                            metaThreadId = std::wstring{ trimWhitespace(readJsonString(payload, L"threadId")) };
                        }
                    }
                    if (const auto m = prettyModelName(readJsonString(payload, L"model")); !m.empty())
                    {
                        currentModel = m;
                    }
                    continue;
                }

                if (topType == L"turn_context")
                {
                    auto m = prettyModelName(readJsonString(payload, L"model"));
                    if (m.empty())
                    {
                        if (const auto info = tryGetJsonObject(payload, L"info"))
                        {
                            m = prettyModelName(readJsonString(info, L"model"));
                        }
                    }
                    if (m.empty())
                    {
                        if (const auto collab = tryGetJsonObject(payload, L"collaboration_mode"))
                        {
                            if (const auto settings = tryGetJsonObject(collab, L"settings"))
                            {
                                m = prettyModelName(readJsonString(settings, L"model"));
                            }
                        }
                    }
                    if (!m.empty())
                    {
                        currentModel = m;
                    }
                    continue;
                }

                if (topType == L"token_usage_record")
                {
                    flushPending();
                    skipNextMatchingLast.reset();

                    const auto rawOpt = parseCodexRawUsage(tryGetJsonObject(payload, L"usage"));
                    if (!rawOpt.has_value() || rawOpt->IsZero())
                    {
                        continue;
                    }
                    const auto recThreadId = std::wstring{ trimWhitespace(readJsonString(payload, L"thread_id")) };
                    if (!recThreadId.empty() && !metaThreadId.empty() && recThreadId != metaThreadId)
                    {
                        // Forked rollout replaying parent thread's record -> suppress paired token_count too.
                        skipNextMatchingLast = *rawOpt;
                        continue;
                    }
                    const auto respId = std::wstring{ trimWhitespace(readJsonString(payload, L"response_id")) };
                    if (!respId.empty() && !localSeenResponseIds.insert(respId).second)
                    {
                        skipNextMatchingLast = *rawOpt;
                        continue;
                    }
                    const int64_t tsMs = readJsonTimestampMs(obj, L"timestamp", stamp.MtimeMs);
                    pendingUsage = PendingUsage{ tsMs, currentModel, *rawOpt, respId };
                    continue;
                }

                if (topType != L"event_msg")
                {
                    continue;
                }

                const auto payloadType = readJsonString(payload, L"type");
                if (payloadType == L"thread_settings_applied")
                {
                    if (const auto tsObj = tryGetJsonObject(payload, L"thread_settings"))
                    {
                        if (const auto m = prettyModelName(readJsonString(tsObj, L"model")); !m.empty())
                        {
                            currentModel = m;
                        }
                    }
                    continue;
                }
                if (payloadType != L"token_count")
                {
                    continue;
                }

                const int64_t tsMs = readJsonTimestampMs(obj, L"timestamp", stamp.MtimeMs);

                // Always keep the LATEST rate_limits snapshot by timestamp (fixing oldest-lock bug).
                std::wstring limitSource;
                if (const auto rl = tryGetJsonObject(payload, L"rate_limits"))
                {
                    limitSource = readJsonString(rl, L"limit_id");
                    const auto primary = parseCodexRateLimitWindow(rl, L"primary");
                    const auto secondary = parseCodexRateLimitWindow(rl, L"secondary");
                    if ((primary.Valid || secondary.Valid) && tsMs >= entry.RateLimits.UpdatedAtMs)
                    {
                        entry.RateLimits.Primary = primary;
                        entry.RateLimits.Secondary = secondary;
                        entry.RateLimits.UpdatedAtMs = tsMs;
                    }
                }

                const auto info = tryGetJsonObject(payload, L"info");
                if (!info)
                {
                    continue;
                }
                if (auto m = prettyModelName(readJsonString(info, L"model")); !m.empty())
                {
                    currentModel = m;
                }
                else if (auto m2 = prettyModelName(readJsonString(info, L"model_name")); !m2.empty())
                {
                    currentModel = m2;
                }
                else if (auto m3 = prettyModelName(readJsonString(payload, L"model")); !m3.empty())
                {
                    currentModel = m3;
                }

                const auto totalOpt = parseCodexRawUsage(tryGetJsonObject(info, L"total_token_usage"));
                const auto lastOpt = parseCodexRawUsage(tryGetJsonObject(info, L"last_token_usage"));
                if (!totalOpt.has_value() && !lastOpt.has_value())
                {
                    continue;
                }

                const SnapshotSig sig{ totalOpt, lastOpt };

                if (skipNextMatchingLast.has_value())
                {
                    const auto skipRaw = *skipNextMatchingLast;
                    skipNextMatchingLast.reset();
                    if (lastOpt.has_value() && lastOpt->MatchesCore(skipRaw))
                    {
                        if (totalOpt.has_value())
                        {
                            lastSigBySource[limitSource] = sig;
                            if (totalHighWater.has_value())
                            {
                                totalHighWater->MergeHighWater(*totalOpt);
                            }
                            else
                            {
                                totalHighWater = *totalOpt;
                            }
                        }
                        previousSig = sig;
                        continue;
                    }
                }

                std::wstring pairedResponseId;
                if (pendingUsage.has_value())
                {
                    const auto pending = std::move(*pendingUsage);
                    pendingUsage.reset();
                    if (lastOpt.has_value() && lastOpt->MatchesCore(pending.Raw))
                    {
                        pairedResponseId = pending.ResponseId;
                    }
                    else
                    {
                        emitRecord(pending.Raw, pending.TsMs, pending.Model, pending.ResponseId);
                    }
                }

                const bool duplicateSnapshot =
                    totalOpt.has_value() &&
                    ((lastSigBySource.contains(limitSource) && lastSigBySource[limitSource] == sig) ||
                     (previousSig.has_value() && *previousSig == sig));

                if (totalOpt.has_value())
                {
                    lastSigBySource[limitSource] = sig;
                }
                previousSig = sig;

                std::optional<CodexRawTuple> deltaRaw;
                if (!duplicateSnapshot)
                {
                    if (lastOpt.has_value() && !lastOpt->IsZero())
                    {
                        deltaRaw = *lastOpt;
                    }
                    else if (totalOpt.has_value())
                    {
                        const auto d = totalOpt->DeltaFrom(totalHighWater);
                        if (!d.IsZero())
                        {
                            deltaRaw = d;
                        }
                    }
                }

                if (totalOpt.has_value())
                {
                    if (totalHighWater.has_value())
                    {
                        totalHighWater->MergeHighWater(*totalOpt);
                    }
                    else
                    {
                        totalHighWater = *totalOpt;
                    }
                }

                if (deltaRaw.has_value())
                {
                    emitRecord(*deltaRaw, tsMs, currentModel, pairedResponseId);
                }
            }

            flushPending();
            if (!currentModel.empty() && currentModel != L"codex")
            {
                entry.LastModel = currentModel;
            }
            return entry;
        }

        // -----------------------------------------------------------------
        // Antigravity (AGY) SQLite primary + streaming transcript fallback
        // -----------------------------------------------------------------
        struct AgyCandidate
        {
            std::wstring Uuid;
            std::wstring KeyLower;
            std::filesystem::path DbPath;
            std::filesystem::path WalPath;
            std::filesystem::path TranscriptFull;
            std::filesystem::path TranscriptCompact;
            std::vector<FileStamp> Stamps;
            int64_t LatestMtimeMs{ 0 };
        };

        std::vector<std::filesystem::path> collectAntigravityRoots(const std::filesystem::path& homeDir)
        {
            static constexpr std::array<const wchar_t*, 5> subDirs{
                L"antigravity",
                L"antigravity-cli",
                L"antigravity-ide",
                L"antigravity-insiders",
                L"antigravity-acp",
            };
            std::vector<std::filesystem::path> roots;
            std::unordered_set<std::wstring> seen;
            const auto geminiDir = homeDir / L".gemini";
            std::error_code ec;
            for (const auto* sub : subDirs)
            {
                const auto base = geminiDir / sub;
                const bool hasConv = std::filesystem::is_directory(base / L"conversations", ec) && !ec;
                const bool hasBrain = std::filesystem::is_directory(base / L"brain", ec) && !ec;
                if (hasConv || hasBrain)
                {
                    const auto canonical = std::filesystem::weakly_canonical(base, ec);
                    const auto key = toLowerAscii((ec ? base : canonical).wstring());
                    if (seen.insert(key).second)
                    {
                        roots.push_back(base);
                    }
                }
            }
            return roots;
        }

        std::wstring readAgyDefaultModel(const std::filesystem::path& homeDir)
        {
            using namespace winrt::Windows::Data::Json;
            for (const auto& root : collectAntigravityRoots(homeDir))
            {
                const auto raw = readWholeFileLimited(root / L"settings.json", 64 * 1024);
                if (raw.empty())
                {
                    continue;
                }
                JsonObject obj{ nullptr };
                if (JsonObject::TryParse(winrt::to_hstring(raw), obj) && obj)
                {
                    if (const auto m = prettyModelName(readJsonString(obj, L"model")); !m.empty())
                    {
                        return m;
                    }
                }
            }
            return {};
        }

        std::vector<AgyCandidate> collectAntigravityCandidates(const std::filesystem::path& homeDir, const int64_t mtimeCutoffMs)
        {
            std::vector<AgyCandidate> out;
            std::unordered_set<std::wstring> seenUuids;
            std::error_code ec;

            for (const auto& base : collectAntigravityRoots(homeDir))
            {
                const auto convDir = base / L"conversations";
                const auto brainDir = base / L"brain";

                std::vector<std::wstring> uuids;
                std::unordered_set<std::wstring> localSeen;

                if (std::filesystem::is_directory(convDir, ec) && !ec)
                {
                    for (const auto& entry : std::filesystem::directory_iterator(convDir, std::filesystem::directory_options::skip_permission_denied, ec))
                    {
                        if (ec)
                        {
                            break;
                        }
                        std::error_code eec;
                        if (!entry.is_regular_file(eec) || eec)
                        {
                            continue;
                        }
                        const auto& p = entry.path();
                        if (!equalsIgnoreCaseAscii(p.extension().wstring(), L".db"))
                        {
                            continue;
                        }
                        const auto stem = p.stem().wstring();
                        const auto key = toLowerAscii(stem);
                        if (!key.empty() && localSeen.insert(key).second)
                        {
                            uuids.push_back(stem);
                        }
                    }
                }

                if (std::filesystem::is_directory(brainDir, ec) && !ec)
                {
                    for (const auto& entry : std::filesystem::directory_iterator(brainDir, std::filesystem::directory_options::skip_permission_denied, ec))
                    {
                        if (ec)
                        {
                            break;
                        }
                        std::error_code eec;
                        if (!entry.is_directory(eec) || eec)
                        {
                            continue;
                        }
                        const auto name = entry.path().filename().wstring();
                        const auto key = toLowerAscii(name);
                        if (!key.empty() && localSeen.insert(key).second)
                        {
                            uuids.push_back(name);
                        }
                    }
                }

                std::sort(uuids.begin(), uuids.end());

                for (const auto& uuid : uuids)
                {
                    const auto key = toLowerAscii(uuid);
                    const auto dbPath = convDir / (uuid + L".db");
                    auto walNative = dbPath.native();
                    walNative.append(L"-wal");
                    const std::filesystem::path walPath{ walNative };
                    const auto logsDir = brainDir / uuid / L".system_generated" / L"logs";
                    const auto trFull = logsDir / L"transcript_full.jsonl";
                    const auto trCompact = logsDir / L"transcript.jsonl";

                    const auto sDb = readFileStamp(dbPath);
                    const auto sWal = readFileStamp(walPath);
                    const auto sFull = readFileStamp(trFull);
                    const auto sCompact = readFileStamp(trCompact);

                    const int64_t latestMtime = std::max({ sDb.MtimeMs, sWal.MtimeMs, sFull.MtimeMs, sCompact.MtimeMs });
                    if (latestMtime < mtimeCutoffMs)
                    {
                        continue;
                    }
                    if (!seenUuids.insert(key).second)
                    {
                        continue;
                    }

                    AgyCandidate cand{};
                    cand.Uuid = uuid;
                    cand.KeyLower = key;
                    cand.DbPath = dbPath;
                    cand.WalPath = walPath;
                    cand.TranscriptFull = trFull;
                    cand.TranscriptCompact = trCompact;
                    cand.Stamps = { sDb, sWal, sFull, sCompact };
                    cand.LatestMtimeMs = latestMtime;
                    out.emplace_back(std::move(cand));
                }
            }
            return out;
        }

        IndexedFileEntry parseAntigravitySession(const AgyCandidate& cand,
                                                 const int64_t scanStartedMs,
                                                 const int64_t retentionCutoffMs,
                                                 const std::wstring& defaultModel)
        {
            using namespace winrt::Windows::Data::Json;
            IndexedFileEntry entry{};
            entry.Stamps = cand.Stamps;
            entry.LatestMtimeMs = cand.LatestMtimeMs;
            entry.HotOnLastScan = (scanStartedMs - cand.LatestMtimeMs) <= HotFileGraceMs;
            entry.SessionKey = cand.KeyLower;
            entry.LastModel = defaultModel;

            std::unordered_map<int64_t, AgyGenMetaRow> genMetaByStep;
            std::vector<IndexedUsageRecord> rawRecords;
            bool gotSqliteSteps = false;

            // Primary path: read SQLite DB directly via system winsqlite3.dll
            const auto& sqliteApi = getWinSqliteApi();
            if (sqliteApi.Available() && cand.Stamps[0].Exists)
            {
                auto tryOpenAndRead = [&](const bool immutable) -> SqliteReadOutcome {
                    sqlite3_handle* db = nullptr;
                    int openRc = SQLITE_CORRUPT_CODE;
                    if (immutable)
                    {
                        const auto uri = encodeSqliteImmutableUri(cand.DbPath);
                        if (uri.empty())
                        {
                            return SqliteReadOutcome::FatalError;
                        }
                        openRc = sqliteApi.OpenV2(uri.c_str(), &db, SQLITE_OPEN_READONLY_FLAG | SQLITE_OPEN_URI_FLAG | SQLITE_OPEN_NOMUTEX_FLAG, nullptr);
                    }
                    else
                    {
                        const auto utf8Path = wideToUtf8(cand.DbPath.wstring());
                        openRc = sqliteApi.OpenV2(utf8Path.c_str(), &db, SQLITE_OPEN_READONLY_FLAG | SQLITE_OPEN_NOMUTEX_FLAG, nullptr);
                    }
                    if (openRc != SQLITE_OK_CODE || !db)
                    {
                        if (db)
                        {
                            sqliteApi.Close(db);
                        }
                        return isSqliteRetryable(openRc, immutable) ? SqliteReadOutcome::RetryableError : SqliteReadOutcome::FatalError;
                    }
                    const auto closeDb = wil::scope_exit([&]() noexcept { sqliteApi.Close(db); });
                    sqliteApi.BusyTimeout(db, immutable ? 0 : 500);

                    return readAntigravitySqliteConn(
                        sqliteApi,
                        db,
                        immutable,
                        cand.Uuid,
                        retentionCutoffMs,
                        genMetaByStep,
                        rawRecords,
                        entry.LastModel);
                };

                const bool preferImmutable = !hasActiveWalOrShm(cand.DbPath);
                auto outcome = preferImmutable ? tryOpenAndRead(true) : tryOpenAndRead(false);
                if (preferImmutable && outcome != SqliteReadOutcome::SuccessWithSteps && outcome != SqliteReadOutcome::SuccessNoSteps)
                {
                    outcome = tryOpenAndRead(false);
                }
                gotSqliteSteps = (outcome == SqliteReadOutcome::SuccessWithSteps);
            }

            if (gotSqliteSteps)
            {
                std::unordered_map<std::wstring, size_t> compactIdx;
                for (const auto& rec : rawRecords)
                {
                    appendCompactedUnkeyed(entry.Records, compactIdx, rec);
                }
                return entry;
            }

            // Fallback path: full streaming transcript_full.jsonl (preferred) or transcript.jsonl,
            // deduplicating by step_index and supporting gen_metadata join when transcript lacks inline tokens.
            const auto& transcriptPath = cand.Stamps[2].Exists ? cand.TranscriptFull : cand.TranscriptCompact;
            const auto& transcriptStamp = cand.Stamps[2].Exists ? cand.Stamps[2] : cand.Stamps[3];
            if (!transcriptStamp.Exists)
            {
                return entry;
            }

            std::ifstream input{ transcriptPath, std::ios::binary };
            if (!input.is_open())
            {
                return entry;
            }

            std::wstring sessionModel = entry.LastModel;
            std::map<int64_t, IndexedUsageRecord> byStepIndex;
            std::vector<IndexedUsageRecord> unindexed;
            std::string line;

            while (std::getline(input, line))
            {
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                if (line.empty())
                {
                    continue;
                }
                const bool hasInlineTokens = line.find("\"input_tokens\"") != std::string::npos ||
                                             line.find("\"output_tokens\"") != std::string::npos;
                const bool isPlanner = line.find("\"PLANNER_RESPONSE\"") != std::string::npos;
                if (!hasInlineTokens && !(isPlanner && !genMetaByStep.empty()))
                {
                    continue;
                }

                JsonObject obj{ nullptr };
                if (!JsonObject::TryParse(winrt::to_hstring(line), obj) || !obj)
                {
                    continue;
                }
                const auto typeStr = readJsonString(obj, L"type");
                if (!typeStr.empty() && !equalsIgnoreCaseAscii(typeStr, L"PLANNER_RESPONSE"))
                {
                    continue;
                }
                const auto statusStr = readJsonString(obj, L"status");
                if (!statusStr.empty() && !equalsIgnoreCaseAscii(statusStr, L"DONE"))
                {
                    continue;
                }

                if (const auto m = prettyModelName(readJsonString(obj, L"model")); !m.empty())
                {
                    sessionModel = m;
                }
                const int64_t tsMs = readJsonTimestampMs(obj, L"created_at", readJsonTimestampMs(obj, L"timestamp", transcriptStamp.MtimeMs));
                if (tsMs < retentionCutoffMs)
                {
                    continue;
                }

                const bool hasStepIdx = obj.HasKey(L"step_index") && obj.GetNamedValue(L"step_index").ValueType() == JsonValueType::Number;
                const int64_t stepIdx = hasStepIdx ? static_cast<int64_t>(obj.GetNamedNumber(L"step_index")) : -1;

                std::optional<IndexedUsageRecord> built;
                if (hasInlineTokens)
                {
                    const uint64_t inTok = saneTokenCount(readJsonUInt64(obj, L"input_tokens"));
                    const uint64_t outTok = saneTokenCount(readJsonUInt64(obj, L"output_tokens"));
                    const uint64_t crTok = saneTokenCount(readJsonUInt64(obj, L"cache_read_tokens"));
                    const uint64_t cwTok = saneTokenCount(readJsonUInt64(obj, L"cache_write_tokens"));
                    const uint64_t thinkTok = std::min(saneTokenCount(readJsonUInt64(obj, L"thinking_tokens")), outTok);
                    const uint64_t visOut = outTok - thinkTok;
                    const uint64_t total = inTok + cwTok + crTok + visOut + thinkTok;
                    if (total > 0)
                    {
                        IndexedUsageRecord rec{};
                        rec.TsMs = tsMs;
                        rec.Model = sessionModel.empty() ? std::wstring{ L"antigravity" } : sessionModel;
                        rec.InputTokens = inTok;
                        rec.CacheWriteTokens = cwTok;
                        rec.CacheReadTokens = crTok;
                        rec.OutputTokens = visOut;
                        rec.ReasoningTokens = thinkTok;
                        rec.TotalTokens = total;
                        rec.Turns = 1;
                        built = std::move(rec);
                    }
                }
                else if (hasStepIdx)
                {
                    if (const auto it = genMetaByStep.find(stepIdx); it != genMetaByStep.end() && it->second.Usage.has_value())
                    {
                        const auto& metaRow = it->second;
                        if (!metaRow.Model.empty())
                        {
                            sessionModel = metaRow.Model;
                        }
                        built = buildAntigravityRecord(*metaRow.Usage, tsMs, sessionModel);
                    }
                }

                if (built.has_value())
                {
                    if (hasStepIdx)
                    {
                        byStepIndex[stepIdx] = std::move(*built);
                    }
                    else
                    {
                        unindexed.emplace_back(std::move(*built));
                    }
                }
            }

            std::unordered_map<std::wstring, size_t> compactIdx;
            for (const auto& [_, rec] : byStepIndex)
            {
                appendCompactedUnkeyed(entry.Records, compactIdx, rec);
            }
            for (const auto& rec : unindexed)
            {
                appendCompactedUnkeyed(entry.Records, compactIdx, rec);
            }
            if (!sessionModel.empty())
            {
                entry.LastModel = sessionModel;
            }
            return entry;
        }

        // -----------------------------------------------------------------
        // File enumeration helpers (unbounded file count, depth-bounded)
        // -----------------------------------------------------------------
        struct CandidateFile
        {
            std::filesystem::path Path;
            std::wstring KeyLower;
            FileStamp Stamp;
        };

        std::vector<CandidateFile> collectJsonlFiles(const std::filesystem::path& rootDir,
                                                     const int maxDepth,
                                                     const int64_t mtimeCutoffMs)
        {
            std::vector<CandidateFile> files;
            std::error_code ec;
            if (!std::filesystem::is_directory(rootDir, ec) || ec)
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
                if (it.depth() > maxDepth)
                {
                    it.disable_recursion_pending();
                    continue;
                }
                std::error_code entryEc;
                if (!it->is_regular_file(entryEc) || entryEc)
                {
                    continue;
                }
                const auto& p = it->path();
                if (!equalsIgnoreCaseAscii(p.extension().wstring(), L".jsonl"))
                {
                    continue;
                }
                const auto stamp = readFileStamp(p);
                if (stamp.Exists && stamp.MtimeMs >= mtimeCutoffMs)
                {
                    files.push_back({ p, toLowerAscii(p.wstring()), stamp });
                }
            }

            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
                return a.KeyLower < b.KeyLower;
            });
            return files;
        }

        std::vector<CandidateFile> collectCodexCandidates(const std::filesystem::path& codexDir, const int64_t mtimeCutoffMs)
        {
            auto files = collectJsonlFiles(codexDir / L"sessions", 5, mtimeCutoffMs);
            auto archived = collectJsonlFiles(codexDir / L"archived_sessions", 5, mtimeCutoffMs);
            files.insert(files.end(), std::make_move_iterator(archived.begin()), std::make_move_iterator(archived.end()));

            std::unordered_set<std::wstring> seenLogicalNames;
            std::vector<CandidateFile> deduped;
            deduped.reserve(files.size());
            for (auto& f : files)
            {
                const auto logicalName = toLowerAscii(f.Path.filename().wstring());
                if (logicalName.empty() || seenLogicalNames.insert(logicalName).second)
                {
                    deduped.emplace_back(std::move(f));
                }
            }
            return deduped;
        }

        // -----------------------------------------------------------------
        // DeepSeek Harness (dsh) session_projcache JSON parser (zero new deps)
        // -----------------------------------------------------------------
        std::filesystem::path resolveDshHomeDir(const std::filesystem::path& homeDir)
        {
            const auto defaultPath = homeDir / L".dsh";
            std::error_code ec;
            if (std::filesystem::is_directory(defaultPath, ec) && !ec)
            {
                return defaultPath;
            }
            // Respect DSH_HOME only when inspecting the current user's profile dir, keeping
            // synthetic unit-test home directories isolated from host environment variables.
            wil::unique_cotaskmem_string profilePath;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profilePath)) && profilePath)
            {
                if (equalsIgnoreCaseAscii(homeDir.lexically_normal().wstring(),
                                          std::filesystem::path{ profilePath.get() }.lexically_normal().wstring()))
                {
                    const auto len = GetEnvironmentVariableW(L"DSH_HOME", nullptr, 0);
                    if (len > 1 && len <= 32767)
                    {
                        std::wstring envVal(len, L'\0');
                        const auto written = GetEnvironmentVariableW(L"DSH_HOME", envVal.data(), len);
                        if (written > 0 && written < len)
                        {
                            envVal.resize(written);
                            const std::filesystem::path customPath{ envVal };
                            if (std::filesystem::is_directory(customPath, ec) && !ec)
                            {
                                return customPath;
                            }
                        }
                    }
                }
            }
            return defaultPath;
        }

        std::vector<CandidateFile> collectDshCandidates(const std::filesystem::path& dshDir, const int64_t mtimeCutoffMs)
        {
            std::vector<CandidateFile> files;
            const auto sessionsDir = dshDir / L"storages" / L"session_projcache" / L"sessions";
            std::error_code ec;
            if (!std::filesystem::is_directory(sessionsDir, ec) || ec)
            {
                return files;
            }

            for (const auto& entry : std::filesystem::directory_iterator(sessionsDir, std::filesystem::directory_options::skip_permission_denied, ec))
            {
                if (ec)
                {
                    break;
                }
                std::error_code entryEc;
                if (!entry.is_regular_file(entryEc) || entryEc)
                {
                    continue;
                }
                const auto& p = entry.path();
                if (!equalsIgnoreCaseAscii(p.extension().wstring(), L".json"))
                {
                    continue;
                }
                const auto stamp = readFileStamp(p);
                if (stamp.Exists && stamp.MtimeMs >= mtimeCutoffMs)
                {
                    files.push_back({ p, toLowerAscii(p.wstring()), stamp });
                }
            }

            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
                return a.KeyLower < b.KeyLower;
            });
            return files;
        }

        IndexedFileEntry parseDshProjCacheFile(const std::filesystem::path& filePath,
                                               const FileStamp& stamp,
                                               const int64_t scanStartedMs,
                                               const int64_t retentionCutoffMs)
        {
            using namespace winrt::Windows::Data::Json;
            IndexedFileEntry entry{};
            entry.Stamps = { stamp };
            entry.LatestMtimeMs = stamp.MtimeMs;
            entry.HotOnLastScan = (scanStartedMs - stamp.MtimeMs) <= HotFileGraceMs;
            entry.SessionKey = toLowerAscii(filePath.stem().wstring());

            const auto raw = readWholeFileLimited(filePath, 4 * 1024 * 1024);
            if (raw.empty())
            {
                return entry;
            }
            JsonObject root{ nullptr };
            if (!JsonObject::TryParse(winrt::to_hstring(raw), root) || !root)
            {
                return entry;
            }
            const auto record = tryGetJsonObject(root, L"record");
            if (!record)
            {
                return entry;
            }
            const auto rows = tryGetJsonObject(record, L"rows");
            if (!rows)
            {
                return entry;
            }

            const auto tokenUsageRow = tryGetJsonObject(rows, L"tokenUsage");
            const auto tokenUsageVal = tokenUsageRow ? tryGetJsonObject(tokenUsageRow, L"val") : JsonObject{ nullptr };
            const auto totals = tokenUsageVal ? tryGetJsonObject(tokenUsageVal, L"totals") : JsonObject{ nullptr };
            if (!totals)
            {
                return entry;
            }

            const uint64_t uncachedIn = saneTokenCount(readJsonUInt64(totals, L"uncachedInputTokens"));
            const uint64_t cacheWrite = saneTokenCount(readJsonUInt64(totals, L"cacheWriteTokens"));
            const uint64_t cacheRead = saneTokenCount(readJsonUInt64(totals, L"cacheReadTokens"));
            const uint64_t rawOutput = saneTokenCount(readJsonUInt64(totals, L"outputTokens"));
            const uint64_t rawReasoning = saneTokenCount(readJsonUInt64(totals, L"reasoningTokens"));
            const uint64_t reasoning = std::min(rawReasoning, rawOutput);
            const uint64_t visibleOutput = rawOutput - reasoning;
            const uint64_t total = uncachedIn + cacheWrite + cacheRead + visibleOutput + reasoning;
            if (total == 0)
            {
                return entry;
            }

            int64_t createdAtMs = 0;
            if (const auto identity = tryGetJsonObject(record, L"identity"))
            {
                createdAtMs = readJsonTimestampMs(identity, L"createdAt", 0);
            }
            int64_t lastPromptAtMs = 0;
            if (const auto listMetaRow = tryGetJsonObject(rows, L"sessionListMetadata"))
            {
                if (const auto listMetaVal = tryGetJsonObject(listMetaRow, L"val"))
                {
                    lastPromptAtMs = readJsonTimestampMs(listMetaVal, L"lastPromptAt", 0);
                }
            }
            const int64_t tsMs = lastPromptAtMs > 0 ? lastPromptAtMs : (createdAtMs > 0 ? createdAtMs : stamp.MtimeMs);
            if (tsMs < retentionCutoffMs)
            {
                return entry;
            }

            std::wstring model = L"deepseek";
            if (const auto modelRow = tryGetJsonObject(rows, L"modelSelection"))
            {
                if (const auto modelVal = tryGetJsonObject(modelRow, L"val"))
                {
                    if (const auto lastUsed = tryGetJsonObject(modelVal, L"lastUsed"))
                    {
                        if (const auto m = prettyModelName(readJsonString(lastUsed, L"model")); !m.empty())
                        {
                            model = m;
                        }
                    }
                }
            }

            uint32_t turns = 1;
            if (const auto tbRow = tryGetJsonObject(rows, L"turnBoundary"))
            {
                if (const auto tbVal = tryGetJsonObject(tbRow, L"val"))
                {
                    const auto lastTurn = readJsonUInt64(tbVal, L"lastTurn");
                    if (lastTurn > 0 && lastTurn <= 100'000ull)
                    {
                        turns = static_cast<uint32_t>(lastTurn);
                    }
                }
            }

            IndexedUsageRecord rec{};
            rec.TsMs = tsMs;
            rec.Model = model;
            rec.InputTokens = uncachedIn;
            rec.CacheWriteTokens = cacheWrite;
            rec.CacheReadTokens = cacheRead;
            rec.OutputTokens = visibleOutput;
            rec.ReasoningTokens = reasoning;
            rec.TotalTokens = total;
            rec.Turns = turns;
            entry.LastModel = model;
            entry.Records.emplace_back(std::move(rec));
            return entry;
        }

        // -----------------------------------------------------------------
        // Persistent incremental disk index load / save
        // -----------------------------------------------------------------
        void appendJsonEscaped(std::string& out, const std::wstring_view wide)
        {
            const auto utf8 = wideToUtf8(wide);
            out.push_back('"');
            for (const unsigned char ch : utf8)
            {
                switch (ch)
                {
                case '"':
                    out.append("\\\"");
                    break;
                case '\\':
                    out.append("\\\\");
                    break;
                case '\b':
                    out.append("\\b");
                    break;
                case '\f':
                    out.append("\\f");
                    break;
                case '\n':
                    out.append("\\n");
                    break;
                case '\r':
                    out.append("\\r");
                    break;
                case '\t':
                    out.append("\\t");
                    break;
                default:
                    if (ch < 0x20)
                    {
                        char buf[8]{};
                        sprintf_s(buf, "\\u%04x", ch);
                        out.append(buf);
                    }
                    else
                    {
                        out.push_back(static_cast<char>(ch));
                    }
                    break;
                }
            }
            out.push_back('"');
        }

        void serializeSection(std::string& out, const std::string_view name, const ProviderIndexSection& section)
        {
            out.push_back('"');
            out.append(name);
            out.append("\":{\"v\":");
            out.append(std::to_string(section.ParserVersion));
            out.append(",\"e\":{");
            bool firstEntry = true;
            for (const auto& [key, entry] : section.Entries)
            {
                if (!firstEntry)
                {
                    out.push_back(',');
                }
                firstEntry = false;
                appendJsonEscaped(out, key);
                out.append(":{\"s\":[");
                for (size_t i = 0; i < entry.Stamps.size(); ++i)
                {
                    if (i > 0)
                    {
                        out.push_back(',');
                    }
                    const auto& st = entry.Stamps[i];
                    out.push_back('[');
                    out.append(st.Exists ? "1," : "0,");
                    out.append(std::to_string(st.MtimeMs));
                    out.push_back(',');
                    out.append(std::to_string(st.ByteLen));
                    out.push_back(']');
                }
                out.append("],\"m\":");
                out.append(std::to_string(entry.LatestMtimeMs));
                out.append(",\"h\":");
                out.append(entry.HotOnLastScan ? "1" : "0");
                if (!entry.SessionKey.empty())
                {
                    out.append(",\"k\":");
                    appendJsonEscaped(out, entry.SessionKey);
                }
                if (!entry.LastModel.empty())
                {
                    out.append(",\"lm\":");
                    appendJsonEscaped(out, entry.LastModel);
                }
                if (entry.RateLimits.UpdatedAtMs > 0 && (entry.RateLimits.Primary.Valid || entry.RateLimits.Secondary.Valid))
                {
                    out.append(",\"rl\":{\"u\":");
                    out.append(std::to_string(entry.RateLimits.UpdatedAtMs));
                    if (entry.RateLimits.Primary.Valid)
                    {
                        out.append(",\"p\":[");
                        out.append(fmt::format("{:.2f},{},{}", entry.RateLimits.Primary.UsedPercent, entry.RateLimits.Primary.WindowMinutes, entry.RateLimits.Primary.ResetsAtMs));
                        out.push_back(']');
                    }
                    if (entry.RateLimits.Secondary.Valid)
                    {
                        out.append(",\"q\":[");
                        out.append(fmt::format("{:.2f},{},{}", entry.RateLimits.Secondary.UsedPercent, entry.RateLimits.Secondary.WindowMinutes, entry.RateLimits.Secondary.ResetsAtMs));
                        out.push_back(']');
                    }
                    out.push_back('}');
                }
                out.append(",\"r\":[");
                for (size_t i = 0; i < entry.Records.size(); ++i)
                {
                    if (i > 0)
                    {
                        out.push_back(',');
                    }
                    const auto& r = entry.Records[i];
                    out.push_back('[');
                    appendJsonEscaped(out, r.DedupKey);
                    out.push_back(',');
                    out.append(std::to_string(r.TsMs));
                    out.push_back(',');
                    appendJsonEscaped(out, r.Model);
                    out.append(fmt::format(",{},{},{},{},{},{},{}",
                                           r.InputTokens,
                                           r.CacheWriteTokens,
                                           r.CacheReadTokens,
                                           r.OutputTokens,
                                           r.ReasoningTokens,
                                           r.TotalTokens,
                                           r.Turns));
                    out.push_back(']');
                }
                out.append("]}");
            }
            out.append("}}");
        }

        void parseSectionFromJson(const winrt::Windows::Data::Json::JsonObject& root,
                                  const winrt::hstring& name,
                                  const uint32_t expectedVersion,
                                  ProviderIndexSection& target)
        {
            using namespace winrt::Windows::Data::Json;
            target.ParserVersion = expectedVersion;
            target.Entries.clear();

            const auto secObj = tryGetJsonObject(root, name);
            if (!secObj)
            {
                return;
            }
            const auto version = static_cast<uint32_t>(readJsonUInt64(secObj, L"v"));
            if (version != expectedVersion)
            {
                return;
            }
            const auto entriesObj = tryGetJsonObject(secObj, L"e");
            if (!entriesObj)
            {
                return;
            }

            for (const auto& pair : entriesObj)
            {
                if (pair.Value().ValueType() != JsonValueType::Object)
                {
                    continue;
                }
                const auto eObj = pair.Value().GetObject();
                IndexedFileEntry entry{};
                entry.LatestMtimeMs = static_cast<int64_t>(readJsonDouble(eObj, L"m", 0.0));
                entry.HotOnLastScan = readJsonUInt64(eObj, L"h") != 0;
                entry.SessionKey = readJsonString(eObj, L"k");
                entry.LastModel = readJsonString(eObj, L"lm");

                if (eObj.HasKey(L"s") && eObj.GetNamedValue(L"s").ValueType() == JsonValueType::Array)
                {
                    for (const auto& stVal : eObj.GetNamedArray(L"s"))
                    {
                        if (stVal.ValueType() != JsonValueType::Array)
                        {
                            continue;
                        }
                        const auto arr = stVal.GetArray();
                        if (arr.Size() >= 3)
                        {
                            FileStamp st{};
                            st.Exists = arr.GetNumberAt(0) != 0.0;
                            st.MtimeMs = static_cast<int64_t>(arr.GetNumberAt(1));
                            st.ByteLen = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(2)));
                            entry.Stamps.push_back(st);
                        }
                    }
                }

                if (const auto rlObj = tryGetJsonObject(eObj, L"rl"))
                {
                    entry.RateLimits.UpdatedAtMs = static_cast<int64_t>(readJsonDouble(rlObj, L"u", 0.0));
                    auto readWin = [&](const winrt::hstring& wKey, UsageRateLimitWindow& outWin) {
                        if (rlObj.HasKey(wKey) && rlObj.GetNamedValue(wKey).ValueType() == JsonValueType::Array)
                        {
                            const auto arr = rlObj.GetNamedArray(wKey);
                            if (arr.Size() >= 3)
                            {
                                outWin.Valid = true;
                                outWin.UsedPercent = arr.GetNumberAt(0);
                                outWin.WindowMinutes = static_cast<uint32_t>(std::max(0.0, arr.GetNumberAt(1)));
                                outWin.ResetsAtMs = static_cast<int64_t>(arr.GetNumberAt(2));
                            }
                        }
                    };
                    readWin(L"p", entry.RateLimits.Primary);
                    readWin(L"q", entry.RateLimits.Secondary);
                }

                if (eObj.HasKey(L"r") && eObj.GetNamedValue(L"r").ValueType() == JsonValueType::Array)
                {
                    for (const auto& recVal : eObj.GetNamedArray(L"r"))
                    {
                        if (recVal.ValueType() != JsonValueType::Array)
                        {
                            continue;
                        }
                        const auto arr = recVal.GetArray();
                        if (arr.Size() < 10)
                        {
                            continue;
                        }
                        IndexedUsageRecord rec{};
                        rec.DedupKey = std::wstring{ arr.GetStringAt(0) };
                        rec.TsMs = static_cast<int64_t>(arr.GetNumberAt(1));
                        rec.Model = std::wstring{ arr.GetStringAt(2) };
                        rec.InputTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(3)));
                        rec.CacheWriteTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(4)));
                        rec.CacheReadTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(5)));
                        rec.OutputTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(6)));
                        rec.ReasoningTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(7)));
                        rec.TotalTokens = static_cast<uint64_t>(std::max(0.0, arr.GetNumberAt(8)));
                        rec.Turns = static_cast<uint32_t>(std::max(0.0, arr.GetNumberAt(9)));
                        entry.Records.emplace_back(std::move(rec));
                    }
                }

                target.Entries.emplace(std::wstring{ pair.Key() }, std::move(entry));
            }
        }

        UsageDiskIndex loadDiskIndex(const std::filesystem::path& cachePath)
        {
            using namespace winrt::Windows::Data::Json;
            UsageDiskIndex idx{};
            if (cachePath.empty())
            {
                return idx;
            }
            try
            {
                const auto raw = readWholeFileLimited(cachePath, MaxIndexFileBytes);
                if (raw.empty())
                {
                    return idx;
                }
                JsonObject root{ nullptr };
                if (!JsonObject::TryParse(winrt::to_hstring(raw), root) || !root)
                {
                    return idx;
                }
                if (static_cast<uint32_t>(readJsonUInt64(root, L"fv")) != IndexFormatVersion)
                {
                    return idx;
                }
                parseSectionFromJson(root, L"claude", ClaudeParserVersion, idx.Claude);
                parseSectionFromJson(root, L"codex", CodexParserVersion, idx.Codex);
                parseSectionFromJson(root, L"agy", AgyParserVersion, idx.Agy);
                parseSectionFromJson(root, L"dsh", DshParserVersion, idx.Dsh);
            }
            catch (...)
            {
                return {};
            }
            return idx;
        }

        void saveDiskIndexAtomic(const std::filesystem::path& cachePath, const UsageDiskIndex& idx) noexcept
        {
            if (cachePath.empty())
            {
                return;
            }
            try
            {
                std::error_code ec;
                std::filesystem::create_directories(cachePath.parent_path(), ec);

                std::string json;
                json.reserve(64 * 1024);
                json.append("{\"fv\":");
                json.append(std::to_string(IndexFormatVersion));
                json.push_back(',');
                serializeSection(json, "claude", idx.Claude);
                json.push_back(',');
                serializeSection(json, "codex", idx.Codex);
                json.push_back(',');
                serializeSection(json, "agy", idx.Agy);
                json.push_back(',');
                serializeSection(json, "dsh", idx.Dsh);
                json.push_back('}');

                auto tmpPath = cachePath;
                tmpPath += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
                {
                    std::ofstream out{ tmpPath, std::ios::binary | std::ios::trunc };
                    if (!out.is_open())
                    {
                        return;
                    }
                    out.write(json.data(), static_cast<std::streamsize>(json.size()));
                    out.flush();
                    if (!out.good())
                    {
                        return;
                    }
                }
                MoveFileExW(tmpPath.c_str(), cachePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            }
            catch (...)
            {
            }
        }
    }

    double WorkspaceUsageInspector::EstimateCostUsd(const std::wstring_view provider,
                                                    const std::wstring_view model,
                                                    const uint64_t input,
                                                    const uint64_t output,
                                                    const uint64_t cacheRead,
                                                    const uint64_t cacheWrite,
                                                    const uint64_t reasoning) noexcept
    {
        const auto lowered = toLowerAscii(model);
        const uint64_t billedOutput = output + reasoning;

        // DeepSeek Harness (dsh) and DeepSeek endpoints (also commonly used via Claude Code ANTHROPIC_BASE_URL)
        if (provider == L"dsh" || lowered.find(L"deepseek") != std::wstring::npos)
        {
            const double inRate = 0.28;
            const double crRate = 0.028;
            const double outRate = 0.42;
            return (static_cast<double>(input + cacheWrite) * inRate +
                    static_cast<double>(cacheRead) * crRate +
                    static_cast<double>(billedOutput) * outRate) /
                   1'000'000.0;
        }

        // Claude models (whether invoked natively or via Antigravity 3P)
        if (provider == L"claude" || lowered.find(L"claude") != std::wstring::npos)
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
                    static_cast<double>(billedOutput) * outRate +
                    static_cast<double>(cacheRead) * crRate +
                    static_cast<double>(cacheWrite) * cwRate) /
                   1'000'000.0;
        }

        // Codex / OpenAI models (input is already normalized to uncached input tokens)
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
            return (static_cast<double>(input + cacheWrite) * inRate +
                    static_cast<double>(cacheRead) * crRate +
                    static_cast<double>(billedOutput) * outRate) /
                   1'000'000.0;
        }

        // Antigravity (AGY) / Gemini models
        double inRate = 1.25;
        double outRate = 10.0;
        double crRate = 0.125;
        if (lowered.find(L"flash") != std::wstring::npos ||
            lowered.find(L"lite") != std::wstring::npos ||
            lowered.find(L"hydrogen") != std::wstring::npos)
        {
            inRate = 0.30;
            outRate = 2.50;
            crRate = 0.03;
        }
        return (static_cast<double>(input + cacheWrite) * inRate +
                static_cast<double>(cacheRead) * crRate +
                static_cast<double>(billedOutput) * outRate) /
               1'000'000.0;
    }

    std::wstring WorkspaceUsageInspector::FormatTokens(const uint64_t tokens)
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

    std::wstring WorkspaceUsageInspector::FormatUsd(const double usd)
    {
        wchar_t buf[64]{};
        swprintf_s(buf, L"$%.2f", std::max(0.0, usd));
        return buf;
    }

    std::wstring WorkspaceUsageInspector::FormatResetCountdown(const int64_t resetsAtMs, const int64_t nowMs)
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

    std::wstring WorkspaceUsageInspector::FormatRelativeAge(const int64_t updatedAtMs, const int64_t nowMs)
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

    std::optional<int64_t> WorkspaceUsageInspector::ParseIso8601TimestampMs(const std::wstring_view text) noexcept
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

        const int64_t days = daysFromCivil(year, month, day);
        const int64_t totalSeconds = days * 86'400ll +
                                     static_cast<int64_t>(hour) * 3600ll +
                                     static_cast<int64_t>(minute) * 60ll +
                                     static_cast<int64_t>(second) -
                                     static_cast<int64_t>(tzOffsetMinutes) * 60ll;
        return totalSeconds * 1000ll + millis;
    }

    std::filesystem::path WorkspaceUsageInspector::DefaultIndexCachePath() noexcept
    {
        try
        {
            wil::unique_cotaskmem_string localAppData;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData && *localAppData.get() != L'\0')
            {
                return std::filesystem::path{ localAppData.get() } / L"Dubhe" / L"usage-index-v1.json";
            }
        }
        catch (...)
        {
        }
        return {};
    }

    WorkspaceUsageSnapshot WorkspaceUsageInspector::InspectCurrentUser(const std::filesystem::path& indexCachePath)
    {
        wil::unique_cotaskmem_string profilePath;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profilePath)) && profilePath)
        {
            const auto effectiveCache = indexCachePath.empty() ? DefaultIndexCachePath() : indexCachePath;
            return Inspect(std::filesystem::path{ profilePath.get() }, 0, effectiveCache);
        }
        return {};
    }

    WorkspaceUsageSnapshot WorkspaceUsageInspector::Inspect(const std::filesystem::path& homeDir,
                                                            int64_t nowMs,
                                                            const std::filesystem::path& indexCachePath)
    {
        const auto scanStartClock = std::chrono::steady_clock::now();
        if (nowMs <= 0)
        {
            nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
        }

        WorkspaceUsageSnapshot snap{};
        snap.GeneratedAtMs = nowMs;

        const int64_t currentHourStart = floorToLocalHourMs(nowMs);
        const int64_t oldest24hStart = currentHourStart - 23ll * 3'600'000ll;
        const int64_t todayStart = startOfLocalDayMs(nowMs);
        const int64_t oldest7dStart = todayStart - 6ll * 86'400'000ll;
        const int64_t oldest30dStart = todayStart - (ScanHorizonDays - 1ll) * 86'400'000ll;
        const int64_t cutoff24h = nowMs - 24ll * 3'600'000ll;
        const int64_t cutoff7d = nowMs - 7ll * 86'400'000ll;
        const int64_t cutoff30d = oldest30dStart;
        const int64_t mtimeCutoffMs = oldest30dStart - 86'400'000ll; // 1-day buffer for timezone/mtime skew
        const int64_t retentionCutoffMs = nowMs - IndexRetentionDays * 86'400'000ll;

        static constexpr std::array<const wchar_t*, 7> DayNames{ L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat" };

        for (size_t i = 0; i < 24; ++i)
        {
            const int64_t startMs = oldest24hStart + static_cast<int64_t>(i) * 3'600'000ll;
            const auto localTm = toLocalTm(startMs);
            wchar_t labelBuf[16]{};
            swprintf_s(labelBuf, L"%02d:00", localTm.tm_hour);
            snap.Buckets24h[i].StartMs = startMs;
            snap.Buckets24h[i].Label = labelBuf;
        }
        for (size_t i = 0; i < 7; ++i)
        {
            const int64_t startMs = oldest7dStart + static_cast<int64_t>(i) * 86'400'000ll;
            const auto localTm = toLocalTm(startMs);
            wchar_t dateBuf[16]{};
            swprintf_s(dateBuf, L"%02d/%02d", localTm.tm_mon + 1, localTm.tm_mday);
            snap.Buckets7d[i].StartMs = startMs;
            snap.Buckets7d[i].Label = DayNames[static_cast<size_t>(std::clamp(localTm.tm_wday, 0, 6))];
            snap.Buckets7d[i].DateLabel = dateBuf;
        }
        for (size_t i = 0; i < 30; ++i)
        {
            const int64_t startMs = oldest30dStart + static_cast<int64_t>(i) * 86'400'000ll;
            const auto localTm = toLocalTm(startMs);
            wchar_t dateBuf[16]{};
            swprintf_s(dateBuf, L"%02d/%02d", localTm.tm_mon + 1, localTm.tm_mday);
            snap.Buckets30d[i].StartMs = startMs;
            snap.Buckets30d[i].Label = dateBuf;
            snap.Buckets30d[i].DateLabel = dateBuf;
        }

        // Load persistent index under lock (copying/updating per-cache-path cleanly)
        std::unique_lock indexLock{ g_usageIndexMutex };
        UsageDiskIndex diskIndex = loadDiskIndex(indexCachePath);
        bool indexDirty = false;
        uint32_t cacheHitFiles = 0;
        uint32_t parsedFiles = 0;

        // 1. Read provider settings metadata
        const auto claudeDir = homeDir / L".claude";
        const auto codexDir = homeDir / L".codex";
        const auto claudeMeta = readClaudeSettingsInfo(claudeDir);
        snap.Claude.CurrentModel = claudeMeta.DefaultModel;
        snap.Claude.IsThirdPartyEndpoint = claudeMeta.IsThirdParty;
        snap.Claude.ApiEndpointLabel = claudeMeta.EndpointLabel;
        snap.Claude.ApiBaseUrlHost = claudeMeta.BaseUrlHost;

        const auto codexDefaultModel = readCodexDefaultModel(codexDir);
        snap.Codex.CurrentModel = codexDefaultModel;

        const auto agyDefaultModel = readAgyDefaultModel(homeDir);
        snap.Agy.CurrentModel = agyDefaultModel;

        // 2. Incrementally sync Claude files
        const auto claudeCandidates = collectJsonlFiles(claudeDir / L"projects", 8, mtimeCutoffMs);
        {
            std::unordered_set<std::wstring> liveKeys;
            for (const auto& cand : claudeCandidates)
            {
                liveKeys.insert(cand.KeyLower);
                const std::vector<FileStamp> curStamps{ cand.Stamp };
                const auto it = diskIndex.Claude.Entries.find(cand.KeyLower);
                const bool cacheHit = it != diskIndex.Claude.Entries.end() &&
                                      it->second.Stamps == curStamps &&
                                      !it->second.HotOnLastScan;
                if (cacheHit)
                {
                    ++cacheHitFiles;
                }
                else
                {
                    diskIndex.Claude.Entries[cand.KeyLower] = parseClaudeFile(
                        cand.Path,
                        cand.Stamp,
                        nowMs,
                        retentionCutoffMs,
                        claudeMeta.DefaultModel);
                    ++parsedFiles;
                    indexDirty = true;
                }
            }
            for (auto it = diskIndex.Claude.Entries.begin(); it != diskIndex.Claude.Entries.end();)
            {
                if (!liveKeys.contains(it->first))
                {
                    it = diskIndex.Claude.Entries.erase(it);
                    indexDirty = true;
                }
                else
                {
                    ++it;
                }
            }
        }

        // 3. Incrementally sync Codex files
        const auto codexCandidates = collectCodexCandidates(codexDir, mtimeCutoffMs);
        {
            std::unordered_set<std::wstring> liveKeys;
            for (const auto& cand : codexCandidates)
            {
                liveKeys.insert(cand.KeyLower);
                const std::vector<FileStamp> curStamps{ cand.Stamp };
                const auto it = diskIndex.Codex.Entries.find(cand.KeyLower);
                const bool cacheHit = it != diskIndex.Codex.Entries.end() &&
                                      it->second.Stamps == curStamps &&
                                      !it->second.HotOnLastScan;
                if (cacheHit)
                {
                    ++cacheHitFiles;
                }
                else
                {
                    diskIndex.Codex.Entries[cand.KeyLower] = parseCodexFile(
                        cand.Path,
                        cand.Stamp,
                        nowMs,
                        retentionCutoffMs,
                        codexDefaultModel);
                    ++parsedFiles;
                    indexDirty = true;
                }
            }
            for (auto it = diskIndex.Codex.Entries.begin(); it != diskIndex.Codex.Entries.end();)
            {
                if (!liveKeys.contains(it->first))
                {
                    it = diskIndex.Codex.Entries.erase(it);
                    indexDirty = true;
                }
                else
                {
                    ++it;
                }
            }
        }

        // 4. Incrementally sync Antigravity (AGY) sessions
        const auto agyCandidates = collectAntigravityCandidates(homeDir, mtimeCutoffMs);
        {
            std::unordered_set<std::wstring> liveKeys;
            for (const auto& cand : agyCandidates)
            {
                liveKeys.insert(cand.KeyLower);
                const auto it = diskIndex.Agy.Entries.find(cand.KeyLower);
                const bool cacheHit = it != diskIndex.Agy.Entries.end() &&
                                      it->second.Stamps == cand.Stamps &&
                                      !it->second.HotOnLastScan;
                if (cacheHit)
                {
                    ++cacheHitFiles;
                }
                else
                {
                    diskIndex.Agy.Entries[cand.KeyLower] = parseAntigravitySession(
                        cand,
                        nowMs,
                        retentionCutoffMs,
                        agyDefaultModel);
                    ++parsedFiles;
                    indexDirty = true;
                }
            }
            for (auto it = diskIndex.Agy.Entries.begin(); it != diskIndex.Agy.Entries.end();)
            {
                if (!liveKeys.contains(it->first))
                {
                    it = diskIndex.Agy.Entries.erase(it);
                    indexDirty = true;
                }
                else
                {
                    ++it;
                }
            }
        }

        // 4b. Incrementally sync DeepSeek Harness (dsh) session_projcache files
        const auto dshDir = resolveDshHomeDir(homeDir);
        const auto dshCandidates = collectDshCandidates(dshDir, mtimeCutoffMs);
        {
            std::unordered_set<std::wstring> liveKeys;
            for (const auto& cand : dshCandidates)
            {
                liveKeys.insert(cand.KeyLower);
                const std::vector<FileStamp> curStamps{ cand.Stamp };
                const auto it = diskIndex.Dsh.Entries.find(cand.KeyLower);
                const bool cacheHit = it != diskIndex.Dsh.Entries.end() &&
                                      it->second.Stamps == curStamps &&
                                      !it->second.HotOnLastScan;
                if (cacheHit)
                {
                    ++cacheHitFiles;
                }
                else
                {
                    diskIndex.Dsh.Entries[cand.KeyLower] = parseDshProjCacheFile(
                        cand.Path,
                        cand.Stamp,
                        nowMs,
                        retentionCutoffMs);
                    ++parsedFiles;
                    indexDirty = true;
                }
            }
            for (auto it = diskIndex.Dsh.Entries.begin(); it != diskIndex.Dsh.Entries.end();)
            {
                if (!liveKeys.contains(it->first))
                {
                    it = diskIndex.Dsh.Entries.erase(it);
                    indexDirty = true;
                }
                else
                {
                    ++it;
                }
            }
        }

        if (indexDirty && !indexCachePath.empty())
        {
            saveDiskIndexAtomic(indexCachePath, diskIndex);
        }
        indexLock.unlock();

        // 5. Global cross-file deduplication & aggregation into 24h / 7d / 30d
        std::unordered_map<std::wstring, UsageModelEntry> models24hMap;
        std::unordered_map<std::wstring, UsageModelEntry> models7dMap;
        std::unordered_map<std::wstring, UsageModelEntry> models30dMap;

        const auto recordAggregated = [&](const std::wstring_view provider,
                                          const IndexedUsageRecord& rec,
                                          UsageProviderSummary& target) {
            if (rec.TsMs < cutoff30d || rec.TotalTokens == 0)
            {
                return;
            }
            const auto cleanModel = rec.Model.empty() ? std::wstring{ provider } : rec.Model;
            const double costUsd = EstimateCostUsd(
                provider,
                cleanModel,
                rec.InputTokens,
                rec.OutputTokens,
                rec.CacheReadTokens,
                rec.CacheWriteTokens,
                rec.ReasoningTokens);

            if (rec.TsMs > target.UpdatedAtMs)
            {
                target.UpdatedAtMs = rec.TsMs;
            }

            UsageTokenBreakdown delta{};
            delta.InputTokens = rec.InputTokens;
            delta.CacheWriteTokens = rec.CacheWriteTokens;
            delta.CacheReadTokens = rec.CacheReadTokens;
            delta.OutputTokens = rec.OutputTokens;
            delta.ReasoningTokens = rec.ReasoningTokens;
            delta.TotalTokens = rec.TotalTokens;
            delta.Turns = rec.Turns;
            delta.EstimatedCostUsd = costUsd;

            const auto addModel = [&](std::unordered_map<std::wstring, UsageModelEntry>& map) {
                const auto key = std::wstring{ provider } + L"::" + cleanModel;
                auto& entry = map[key];
                if (entry.Model.empty())
                {
                    entry.Model = cleanModel;
                    entry.Provider = std::wstring{ provider };
                }
                entry.TotalTokens += rec.TotalTokens;
                entry.InputTokens += rec.InputTokens;
                entry.OutputTokens += rec.OutputTokens;
                entry.CacheReadTokens += rec.CacheReadTokens;
                entry.CacheWriteTokens += rec.CacheWriteTokens;
                entry.ReasoningTokens += rec.ReasoningTokens;
                entry.EstimatedCostUsd += costUsd;
            };

            const auto addBucket = [&](UsageTimeBucket& b) {
                if (provider == L"claude")
                {
                    b.ClaudeTokens += rec.TotalTokens;
                }
                else if (provider == L"codex")
                {
                    b.CodexTokens += rec.TotalTokens;
                }
                else if (provider == L"dsh")
                {
                    b.DshTokens += rec.TotalTokens;
                }
                else
                {
                    b.AgyTokens += rec.TotalTokens;
                }
            };

            // 30d window
            target.MonthTokens += rec.TotalTokens;
            target.EstimatedCostMonthUsd += costUsd;
            target.Turns30d += rec.Turns;
            target.Breakdown30d.Add(delta);
            if (rec.TsMs >= oldest30dStart)
            {
                const auto idx = (rec.TsMs - oldest30dStart) / 86'400'000ll;
                if (idx >= 0 && idx < 30)
                {
                    addBucket(snap.Buckets30d[static_cast<size_t>(idx)]);
                }
                addModel(models30dMap);
            }

            // 7d window
            if (rec.TsMs >= cutoff7d)
            {
                target.WeekTokens += rec.TotalTokens;
                target.InputTokensWeek += rec.InputTokens;
                target.OutputTokensWeek += rec.OutputTokens;
                target.CacheReadTokensWeek += rec.CacheReadTokens;
                target.CacheWriteTokensWeek += rec.CacheWriteTokens;
                target.ReasoningTokensWeek += rec.ReasoningTokens;
                target.EstimatedCostWeekUsd += costUsd;
                target.Turns7d += rec.Turns;
                target.Breakdown7d.Add(delta);
            }
            if (rec.TsMs >= oldest7dStart)
            {
                const auto idx = (rec.TsMs - oldest7dStart) / 86'400'000ll;
                if (idx >= 0 && idx < 7)
                {
                    addBucket(snap.Buckets7d[static_cast<size_t>(idx)]);
                }
                addModel(models7dMap);
            }

            // 24h window
            if (rec.TsMs >= cutoff24h)
            {
                target.Last24hTokens += rec.TotalTokens;
                target.EstimatedCost24hUsd += costUsd;
                target.Breakdown24h.Add(delta);
            }
            if (rec.TsMs >= oldest24hStart)
            {
                const auto idx = (rec.TsMs - oldest24hStart) / 3'600'000ll;
                if (idx >= 0 && idx < 24)
                {
                    addBucket(snap.Buckets24h[static_cast<size_t>(idx)]);
                }
                addModel(models24hMap);
            }
        };

        // Aggregate Claude with global cross-file message.id deduplication and subagent session collapsing
        {
            std::unordered_map<std::wstring, IndexedUsageRecord> globalByMsgId;
            std::unordered_map<std::wstring, std::wstring> msgIdToSessionKey;
            std::vector<std::pair<std::wstring, const IndexedUsageRecord*>> unkeyedRecords;

            for (const auto& [_, entry] : diskIndex.Claude.Entries)
            {
                if (snap.Claude.CurrentModel.empty() && !entry.LastModel.empty())
                {
                    snap.Claude.CurrentModel = entry.LastModel;
                }
                for (const auto& rec : entry.Records)
                {
                    if (!rec.DedupKey.empty())
                    {
                        const auto it = globalByMsgId.find(rec.DedupKey);
                        if (it == globalByMsgId.end())
                        {
                            globalByMsgId.emplace(rec.DedupKey, rec);
                            msgIdToSessionKey.emplace(rec.DedupKey, entry.SessionKey);
                        }
                        else if (claudeRecordWins(rec, it->second))
                        {
                            it->second = rec;
                            msgIdToSessionKey[rec.DedupKey] = entry.SessionKey;
                        }
                    }
                    else
                    {
                        unkeyedRecords.emplace_back(entry.SessionKey, &rec);
                    }
                }
            }

            std::unordered_set<std::wstring> sessions7d;
            std::unordered_set<std::wstring> sessions30d;
            for (const auto& [msgId, rec] : globalByMsgId)
            {
                recordAggregated(L"claude", rec, snap.Claude);
                if (rec.TsMs >= cutoff30d && rec.TotalTokens > 0)
                {
                    sessions30d.insert(msgIdToSessionKey[msgId]);
                }
                if (rec.TsMs >= cutoff7d && rec.TotalTokens > 0)
                {
                    sessions7d.insert(msgIdToSessionKey[msgId]);
                }
            }
            for (const auto& [sessKey, recPtr] : unkeyedRecords)
            {
                recordAggregated(L"claude", *recPtr, snap.Claude);
                if (recPtr->TsMs >= cutoff30d && recPtr->TotalTokens > 0)
                {
                    sessions30d.insert(sessKey);
                }
                if (recPtr->TsMs >= cutoff7d && recPtr->TotalTokens > 0)
                {
                    sessions7d.insert(sessKey);
                }
            }
            snap.Claude.Sessions7d = static_cast<uint32_t>(sessions7d.size());
            snap.Claude.Sessions30d = static_cast<uint32_t>(sessions30d.size());
        }

        // Aggregate Codex with global cross-file response_id deduplication and LATEST rate_limits
        {
            std::unordered_set<std::wstring> seenResponseIds;
            std::unordered_set<std::wstring> sessions7d;
            std::unordered_set<std::wstring> sessions30d;

            for (const auto& [_, entry] : diskIndex.Codex.Entries)
            {
                if (snap.Codex.CurrentModel.empty() && !entry.LastModel.empty())
                {
                    snap.Codex.CurrentModel = entry.LastModel;
                }
                if (entry.RateLimits.UpdatedAtMs > snap.Codex.RateLimitsUpdatedAtMs &&
                    (entry.RateLimits.Primary.Valid || entry.RateLimits.Secondary.Valid))
                {
                    snap.Codex.PrimaryLimit = entry.RateLimits.Primary;
                    snap.Codex.SecondaryLimit = entry.RateLimits.Secondary;
                    snap.Codex.RateLimitsUpdatedAtMs = entry.RateLimits.UpdatedAtMs;
                }

                for (const auto& rec : entry.Records)
                {
                    if (!rec.DedupKey.empty() && !seenResponseIds.insert(rec.DedupKey).second)
                    {
                        continue;
                    }
                    recordAggregated(L"codex", rec, snap.Codex);
                    if (rec.TsMs >= cutoff30d && rec.TotalTokens > 0)
                    {
                        sessions30d.insert(entry.SessionKey);
                    }
                    if (rec.TsMs >= cutoff7d && rec.TotalTokens > 0)
                    {
                        sessions7d.insert(entry.SessionKey);
                    }
                }
            }
            snap.Codex.Sessions7d = static_cast<uint32_t>(sessions7d.size());
            snap.Codex.Sessions30d = static_cast<uint32_t>(sessions30d.size());
        }

        // Aggregate Antigravity (AGY)
        {
            std::unordered_set<std::wstring> sessions7d;
            std::unordered_set<std::wstring> sessions30d;

            for (const auto& [_, entry] : diskIndex.Agy.Entries)
            {
                if (snap.Agy.CurrentModel.empty() && !entry.LastModel.empty())
                {
                    snap.Agy.CurrentModel = entry.LastModel;
                }
                for (const auto& rec : entry.Records)
                {
                    recordAggregated(L"agy", rec, snap.Agy);
                    if (rec.TsMs >= cutoff30d && rec.TotalTokens > 0)
                    {
                        sessions30d.insert(entry.SessionKey);
                    }
                    if (rec.TsMs >= cutoff7d && rec.TotalTokens > 0)
                    {
                        sessions7d.insert(entry.SessionKey);
                    }
                }
            }
            snap.Agy.Sessions7d = static_cast<uint32_t>(sessions7d.size());
            snap.Agy.Sessions30d = static_cast<uint32_t>(sessions30d.size());
        }

        // Aggregate DeepSeek Harness (DSH)
        {
            std::unordered_set<std::wstring> sessions7d;
            std::unordered_set<std::wstring> sessions30d;
            int64_t latestModelTs = 0;

            for (const auto& [_, entry] : diskIndex.Dsh.Entries)
            {
                for (const auto& rec : entry.Records)
                {
                    if (rec.TsMs >= latestModelTs && !entry.LastModel.empty())
                    {
                        latestModelTs = rec.TsMs;
                        snap.Dsh.CurrentModel = entry.LastModel;
                    }
                    recordAggregated(L"dsh", rec, snap.Dsh);
                    if (rec.TsMs >= cutoff30d && rec.TotalTokens > 0)
                    {
                        sessions30d.insert(entry.SessionKey);
                    }
                    if (rec.TsMs >= cutoff7d && rec.TotalTokens > 0)
                    {
                        sessions7d.insert(entry.SessionKey);
                    }
                }
            }
            snap.Dsh.Sessions7d = static_cast<uint32_t>(sessions7d.size());
            snap.Dsh.Sessions30d = static_cast<uint32_t>(sessions30d.size());
        }

        // Unified cache hit rates using mutually-exclusive prompt denominator across all 4 providers
        snap.Claude.CacheHitPercent = snap.Claude.Breakdown7d.CacheHitPercent();
        snap.Codex.CacheHitPercent = snap.Codex.Breakdown7d.CacheHitPercent();
        snap.Agy.CacheHitPercent = snap.Agy.Breakdown7d.CacheHitPercent();
        snap.Dsh.CacheHitPercent = snap.Dsh.Breakdown7d.CacheHitPercent();

        snap.TotalLast24hTokens = snap.Claude.Last24hTokens + snap.Codex.Last24hTokens + snap.Agy.Last24hTokens + snap.Dsh.Last24hTokens;
        snap.TotalWeekTokens = snap.Claude.WeekTokens + snap.Codex.WeekTokens + snap.Agy.WeekTokens + snap.Dsh.WeekTokens;
        snap.TotalMonthTokens = snap.Claude.MonthTokens + snap.Codex.MonthTokens + snap.Agy.MonthTokens + snap.Dsh.MonthTokens;
        snap.TotalEstimatedCost24hUsd = snap.Claude.EstimatedCost24hUsd + snap.Codex.EstimatedCost24hUsd + snap.Agy.EstimatedCost24hUsd + snap.Dsh.EstimatedCost24hUsd;
        snap.TotalEstimatedCostWeekUsd = snap.Claude.EstimatedCostWeekUsd + snap.Codex.EstimatedCostWeekUsd + snap.Agy.EstimatedCostWeekUsd + snap.Dsh.EstimatedCostWeekUsd;
        snap.TotalEstimatedCostMonthUsd = snap.Claude.EstimatedCostMonthUsd + snap.Codex.EstimatedCostMonthUsd + snap.Agy.EstimatedCostMonthUsd + snap.Dsh.EstimatedCostMonthUsd;

        UsageTokenBreakdown weekAll{};
        weekAll.Add(snap.Claude.Breakdown7d);
        weekAll.Add(snap.Codex.Breakdown7d);
        weekAll.Add(snap.Agy.Breakdown7d);
        weekAll.Add(snap.Dsh.Breakdown7d);
        snap.TotalCacheHitPercent = weekAll.CacheHitPercent();

        // Retain top 8 models per source so secondary sources are never starved (matching VibeBar),
        // then sort globally descending by TotalTokens.
        const auto sortModels = [](std::unordered_map<std::wstring, UsageModelEntry>& map) {
            std::unordered_map<std::wstring, std::vector<UsageModelEntry>> bySource;
            for (auto& [_, entry] : map)
            {
                bySource[entry.Provider].emplace_back(std::move(entry));
            }
            std::vector<UsageModelEntry> list;
            for (auto& [_, rows] : bySource)
            {
                std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
                    return a.TotalTokens != b.TotalTokens ? a.TotalTokens > b.TotalTokens : a.Model < b.Model;
                });
                if (rows.size() > 8)
                {
                    rows.resize(8);
                }
                for (auto& row : rows)
                {
                    list.emplace_back(std::move(row));
                }
            }
            std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
                return a.TotalTokens != b.TotalTokens ? a.TotalTokens > b.TotalTokens : a.Model < b.Model;
            });
            return list;
        };

        snap.Models24h = sortModels(models24hMap);
        snap.Models7d = sortModels(models7dMap);
        snap.Models30d = sortModels(models30dMap);

        snap.CacheHitFiles = cacheHitFiles;
        snap.ParsedFiles = parsedFiles;
        snap.ScanDurationMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                        std::chrono::steady_clock::now() - scanStartClock)
                                                        .count());
        return snap;
    }
}
