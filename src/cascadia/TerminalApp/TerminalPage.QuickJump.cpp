// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"
#include "CommandPalette.h"
#include "../../types/inc/utils.hpp"
#include <winrt/Windows.Data.Json.h>
#include <filesystem>
#include <fstream>

using namespace winrt;
using namespace winrt::Microsoft::Terminal;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::UI::Xaml;
using namespace ::Microsoft::Console;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        using StringList = Windows::Foundation::Collections::IVector<hstring>;

        std::vector<hstring> strings(const StringList& values)
        {
            return values ? std::vector<hstring>{ values.begin(), values.end() } : std::vector<hstring>{};
        }

        bool samePath(const std::wstring_view lhs, const std::wstring_view rhs)
        {
            return CompareStringOrdinal(lhs.data(), gsl::narrow_cast<int>(lhs.size()), rhs.data(), gsl::narrow_cast<int>(rhs.size()), TRUE) == CSTR_EQUAL;
        }

        hstring bookmarkText(const hstring& alias, const hstring& path)
        {
            return alias.empty() ? path : alias + L" | " + path;
        }

        void rememberDirectory(const hstring& path)
        {
            const auto state = ApplicationState::SharedInstance();
            auto entries = strings(state.QuickJumpRecentDirectories());
            std::erase_if(entries, [&](const auto& value) { return samePath(path, value); });
            entries.insert(entries.begin(), path);
            if (entries.size() > 12)
            {
                entries.resize(12);
            }
            state.QuickJumpRecentDirectories(single_threaded_vector(std::move(entries)));
        }

        HANDLE rootProcess(const Control::TermControl& control)
        {
            if (control)
            {
                if (const auto connection = control.Connection())
                {
                    if (const auto conpty = connection.try_as<TerminalConnection::ConptyConnection>())
                    {
                        return reinterpret_cast<HANDLE>(conpty.RootProcessHandle());
                    }
                }
            }
            return nullptr;
        }
    }

    bool TerminalPage::_CanJumpInPlace() const
    {
        const auto control = _GetActiveControl();
        const auto handle = rootProcess(control);
        if (!handle || !control.IsAtEmptyShellPrompt())
        {
            return false;
        }
        if (const auto tab = _GetFocusedTab(); !tab || (tab.TabStatus() && tab.TabStatus().IsInputBroadcastActive()))
        {
            return false;
        }
        wchar_t image[MAX_PATH];
        DWORD size = ARRAYSIZE(image);
        if (!QueryFullProcessImageNameW(handle, 0, image, &size))
        {
            return false;
        }
        const auto executable = std::filesystem::path{ image }.filename().wstring();
        return til::equals_insensitive_ascii(executable, L"pwsh.exe") || til::equals_insensitive_ascii(executable, L"powershell.exe");
    }

    void TerminalPage::_QuickJumpDirectory(const hstring& path, const JumpIntent intent, const hstring& alias)
    {
        if (intent == JumpIntent::Remove)
        {
            const auto state = ApplicationState::SharedInstance();
            auto entries = strings(state.QuickJumpDirectories());
            std::erase_if(entries, [&](const auto& value) {
                const auto directory = JumpDirectory::Parse(value);
                return directory && samePath(directory->Path, path);
            });
            state.QuickJumpDirectories(single_threaded_vector(std::move(entries)));
            return;
        }

        if (intent == JumpIntent::Edit)
        {
            // Only explicit edits have a previous key. Prefilling the active path
            // for a new bookmark must not overwrite an existing favorite.
            const auto control = _GetActiveControl();
            const auto initial = path.empty() && control ? control.WorkingDirectory() : bookmarkText(alias, path);
            _OpenWorkspaceInputModal(L"\xE734", RS_(L"QuickJumpAdd"), RS_(L"QuickJumpAlias"),
                                     RS_(L"QuickJumpDirectories"), L"app | D:\\Projects\\app", initial,
                                     RS_(L"WorkspaceSidebar_RenameDialogSave"), RS_(L"WorkspaceSidebar_RenameDialogCancel"),
                                     [path](const hstring& text, hstring& error) {
                const auto directory = JumpDirectory::Parse(text);
                if (!directory || !Utils::IsValidDirectory(directory->Path.c_str()))
                {
                    error = RS_(L"QuickJumpInvalid");
                    return false;
                }
                const auto state = ApplicationState::SharedInstance();
                auto entries = strings(state.QuickJumpDirectories());
                std::erase_if(entries, [&](const auto& value) {
                    const auto other = JumpDirectory::Parse(value);
                    return other && !path.empty() && samePath(other->Path, path);
                });
                for (const auto& value : entries)
                {
                    if (const auto other = JumpDirectory::Parse(value);
                        other && (samePath(other->Path, directory->Path) ||
                                  (!directory->Alias.empty() && til::equals_insensitive_ascii(other->Alias, directory->Alias))))
                    {
                        error = RS_(L"QuickJumpDuplicate");
                        return false;
                    }
                }
                entries.insert(entries.begin(), bookmarkText(hstring{ directory->Alias }, hstring{ directory->Path }));
                state.QuickJumpDirectories(single_threaded_vector(std::move(entries)));
                return true;
            });
            return;
        }

        const auto directory = JumpDirectory::Parse(path);
        if (!directory || !Utils::IsValidDirectory(directory->Path.c_str()))
        {
            _ShowControlNoticeDialog(RS_(L"QuickJumpTitle"), RS_(L"QuickJumpInvalid"));
            return;
        }
        try
        {
            const auto command = directory->PowerShellCommand();
            if (intent == JumpIntent::Open && !command.empty() && _CanJumpInPlace())
            {
                const auto control = _GetActiveControl();
                if (const auto previous = JumpDirectory::Parse(control.WorkingDirectory()))
                {
                    rememberDirectory(hstring{ previous->Path });
                }
                control.SendInput(hstring{ command });
            }
            else
            {
                NewTerminalArgs args;
                args.StartingDirectory(path);
                if (intent == JumpIntent::NewWorkspace)
                {
                    const auto id = _ReserveWorkspaceIdForNewTab();
                    if (auto pane = _MakePane(args, nullptr, nullptr, true, id))
                    {
                        _CreateNewTabFromPane(std::move(pane), -1, id);
                    }
                    else
                    {
                        return;
                    }
                }
                else
                {
                    THROW_IF_FAILED(_OpenNewTab(args));
                }
            }
            rememberDirectory(path);
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            _ShowControlNoticeDialog(RS_(L"QuickJumpTitle"), RS_(L"QuickJumpInvalid"));
        }
    }

    JumpPreview TerminalPage::_QuickJumpUsage(const std::wstring_view provider, const std::wstring_view range) const
    {
        JumpPreview preview;
        const auto& snapshot = _usageSnapshot;
        if (!snapshot.GeneratedAtMs)
        {
            preview.Details = RS_(L"QuickJumpLoading");
            return preview;
        }
        const auto breakdown = snapshot.BreakdownFor(range, provider);
        const auto fill = [&](const auto& buckets) {
            for (const auto& bucket : buckets)
            {
                preview.Trend.push_back(bucket.TokensForProvider(provider));
            }
        };
        if (range == L"7d")
        {
            fill(snapshot.Buckets7d);
        }
        else if (range == L"30d")
        {
            fill(snapshot.Buckets30d);
        }
        else
        {
            fill(snapshot.Buckets24h);
        }
        preview.Summary = hstring{ WorkspaceUsageInspector::FormatTokens(breakdown.TotalTokens) };
        preview.Estimate = hstring{ WorkspaceUsageInspector::FormatUsd(breakdown.EstimatedCostUsd) };
        const auto add = [&](const UsageProviderSummary& agent, const hstring& name) {
            if (provider == L"all")
            {
                const auto tokens = snapshot.BreakdownFor(range, agent.Provider).TotalTokens;
                const auto percent = breakdown.TotalTokens ? 100.0 * static_cast<double>(tokens) / static_cast<double>(breakdown.TotalTokens) : 0.0;
                preview.Metrics.push_back({ name, hstring{ WorkspaceUsageInspector::FormatTokens(tokens) }, percent, hstring{ agent.Provider } });
            }
            else if (provider == agent.Provider)
            {
                if (agent.IsThirdPartyEndpoint || (!agent.PrimaryLimit.Valid && !agent.SecondaryLimit.Valid))
                {
                    preview.Details = RS_(L"QuickJumpNoQuota");
                    return;
                }
                for (const auto& limit : { agent.PrimaryLimit, agent.SecondaryLimit })
                {
                    if (limit.Valid)
                    {
                        const auto remaining = std::clamp(100.0 - limit.UsedPercent, 0.0, 100.0);
                        const auto window = limit.WindowMinutes % 60 ? fmt::format(L"{}m", limit.WindowMinutes) : fmt::format(L"{}h", limit.WindowMinutes / 60);
                        preview.Metrics.push_back({ hstring{ window } + L" " + RS_(L"QuickJumpQuota"), {}, remaining, {} });
                    }
                }
                preview.Details = RS_(L"QuickJumpCache") + L"  " + to_hstring(breakdown.CacheHitPercent()) + L"%";
            }
        };
        add(snapshot.Codex, L"Codex");
        add(snapshot.Claude, L"Claude");
        add(snapshot.Agy, L"AGY");
        add(snapshot.Dsh, L"DSH");
        return preview;
    }

    std::vector<JumpEntry> TerminalPage::_QuickJumpEntries()
    {
        const auto weak = get_weak();
        std::vector<JumpEntry> items;
        if (_WorkspaceItemForTab(_GetFocusedTab()))
        {
            _LoadQuickJumpHistory(++_quickJumpGeneration);
        }
        if (_desktopUsageFeatureEnabled)
        {
            const auto addUsage = [&](const hstring& provider, const hstring& title) {
                items.push_back({
                    .Scope = JumpScope::Usage,
                    .Name = title,
                    .Subtitle = RS_(L"WorkspaceSidebar_UsageSummaryDefault"),
                    .Icon = L"\xE9D9",
                    .Keywords = title + L" usage tokens quota cost 用量查询 费用 额度 剩余配额 用量查詢 費用 額度",
                    .Hint = provider == L"all" ? hstring{ L"Ctrl+Shift+Y" } : hstring{},
                    .Invoke = [weak, provider](JumpIntent, auto range) {
                        if (const auto page = weak.get())
                        {
                            page->_usageProviderFilter = provider;
                            page->_usageRange = range;
                            page->_SetUsageOverlayOpen(true);
                        }
                    },
                    .Preview = [weak, provider](auto range) {
                        if (const auto page = weak.get())
                        {
                            return page->_QuickJumpUsage(provider, range);
                        }
                        return JumpPreview{};
                    },
                    .Provider = provider
                });
            };
            addUsage(L"all", RS_(L"QuickJumpUsage"));
            addUsage(L"codex", L"Codex · " + RS_(L"UsageOverlay_Title"));
            addUsage(L"claude", L"Claude · " + RS_(L"UsageOverlay_Title"));
            addUsage(L"agy", L"AGY · " + RS_(L"UsageOverlay_Title"));
            addUsage(L"dsh", L"DSH · " + RS_(L"UsageOverlay_Title"));
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            if (!_usageOverlayOpen && now - _usageSnapshot.GeneratedAtMs > 60000)
            {
                _RefreshUsageOverlayAsync(false);
            }
        }

        std::vector<hstring> seen;
        const auto addDirectory = [&](const hstring& value, const bool favorite) {
            const auto directory = JumpDirectory::Parse(value);
            if (!directory || std::any_of(seen.begin(), seen.end(), [&](const auto& other) { return samePath(other, directory->Path); }))
            {
                return;
            }
            const hstring path{ directory->Path };
            const hstring alias{ directory->Alias };
            seen.push_back(path);
            const auto name = std::filesystem::path{ directory->Path }.filename().wstring();
            items.push_back({
                .Scope = JumpScope::Directories,
                .Name = alias.empty() ? (name.empty() ? path : hstring{ name }) : alias,
                .Subtitle = path,
                .Icon = favorite ? L"\xE735" : L"\xE8B7",
                .Keywords = RS_(L"QuickJumpDirectories") + L" cd directory folder " + alias + L" " + path,
                .Hint = favorite ? RS_(L"QuickJumpBookmark") : hstring{},
                .Invoke = [weak, path, alias](auto intent, auto) {
                    if (const auto page = weak.get())
                    {
                        page->_QuickJumpDirectory(path, intent, alias);
                    }
                },
                .Preview = [weak, path](auto) {
                    const auto page = weak.get();
                    return JumpPreview{ {}, path + L"\n\n" + (page && page->_CanJumpInPlace() ? RS_(L"QuickJumpInPlace") : RS_(L"QuickJumpNewTab")), {} };
                },
                .Directory = true,
                .Favorite = favorite,
                .Identity = path
            });
        };
        const auto state = ApplicationState::SharedInstance();
        for (const auto& path : strings(state.QuickJumpDirectories()))
        {
            addDirectory(path, true);
        }
        items.push_back({
            .Scope = JumpScope::Directories,
            .Name = RS_(L"QuickJumpAdd"),
            .Subtitle = RS_(L"QuickJumpAlias"),
            .Icon = L"\xE710",
            .Keywords = L"添加目录 收藏当前目录 新增目錄 bookmark add directory",
            .Invoke = [weak](auto, auto) {
                if (const auto page = weak.get())
                {
                    page->_QuickJumpDirectory({}, JumpIntent::Edit);
                }
            }
        });
        for (const auto& path : strings(state.QuickJumpRecentDirectories()))
        {
            addDirectory(path, false);
        }

        if (const auto current = _WorkspaceItemForTab(_GetFocusedTab()))
        {
            items.push_back({
                .Scope = JumpScope::Actions,
                .Name = RS_(L"WorkspaceSidebarSaveSnapshotMenuItem/Text"),
                .Subtitle = current.Title(),
                .Icon = L"\xE74E",
                .Keywords = L"snapshot save 快照",
                .Invoke = [weak, current](auto, auto) {
                    if (const auto page = weak.get(); page && page->_FindWorkspaceIndex(current.WorkspaceId()))
                    {
                        page->_workspaceFeatures->Snapshots().SaveRequested(current);
                    }
                }
            });
        }
        for (const auto& snapshot : _workspaceFeatures->Snapshots().CachedSnapshots())
        {
            items.push_back({
                .Scope = JumpScope::Workspaces,
                .Name = RS_(L"QuickJumpSnapshot") + L" · " + snapshot.Name(),
                .Subtitle = snapshot.RootDirectory(),
                .Icon = L"\xE8B8",
                .Keywords = L"snapshot open 打开快照",
                .Invoke = [weak, id = snapshot.Id()](auto, auto) {
                    if (const auto page = weak.get())
                    {
                        page->OpenWorkspaceSnapshot(id, false);
                    }
                },
                .Identity = L"snapshot:" + to_hstring(snapshot.Id())
            });
        }

        for (const auto& workspace : _WorkspaceItems())
        {
            const auto title = workspace.Title();
            items.push_back({
                .Scope = JumpScope::Workspaces,
                .Name = title,
                .Subtitle = workspace.WorkingDirectory(),
                .Icon = L"\xE7F4",
                .Keywords = RS_(L"QuickJumpWorkspaces") + L" workspace " + workspace.GitBranch() + L" " + title,
                .Hint = workspace.SwitchShortcutText(),
                .Invoke = [weak, workspace](auto, auto) {
                    if (const auto page = weak.get())
                    {
                        page->FocusTab(workspace.SourceTab());
                    }
                },
                .Preview = [workspace](auto) {
                    return JumpPreview{ workspace.GitBranch(), workspace.WorkingDirectory() + L"\n" + workspace.ListeningPortsTooltip(), {} };
                },
                .Identity = to_hstring(workspace.WorkspaceId())
            });
            for (const auto& note : workspace.Notifications())
            {
                items.push_back({
                    .Scope = JumpScope::History,
                    .Name = note.Title(),
                    .Subtitle = title + L" · " + note.TimestampText(),
                    .Icon = L"\xEA8F",
                    .Keywords = L"通知 消息 notification",
                    .Invoke = [weak, note](auto, auto) {
                        if (const auto page = weak.get())
                        {
                            page->_WorkspaceActivateNotificationItemRequested(nullptr, note);
                        }
                    },
                    .Preview = [note](auto) { return JumpPreview{ {}, note.Message(), {} }; }
                });
            }
        }

        for (const auto& tab : _tabs)
        {
            const auto workspace = _WorkspaceItemForTab(tab);
            const auto title = workspace ? workspace.Title() : hstring{};
            const auto surfaceId = workspace ? winrt::get_self<WorkspaceItemViewModel>(workspace)->SurfaceIdForTab(tab) : guid{};
            const auto surfaceKey = surfaceId != guid{} ? to_hstring(surfaceId) : hstring{};
            const auto subtitle = title.empty() ? tab.WorkingDirectory() : title + L" · " + tab.WorkingDirectory();
            const auto select = [weak, target = winrt::make_weak(tab)](auto, auto) {
                if (const auto page = weak.get())
                {
                    if (const auto surface = target.get())
                    {
                        page->FocusTab(surface);
                    }
                }
            };
            items.push_back({
                .Scope = JumpScope::Terminals,
                .Name = tab.Title(),
                .Subtitle = subtitle,
                .Icon = L"\xE756",
                .Keywords = RS_(L"QuickJumpTerminals") + L" terminal tab " + title + L" " + tab.Title(),
                .Hint = tab.SwitchShortcutText(),
                .Invoke = select,
                .Identity = surfaceKey
            });
            addDirectory(tab.WorkingDirectory(), false);

            const auto& ports = _SidebarController().PortsByRoot;
            if (const auto impl = _GetTabImpl(tab); !ports.empty() && impl && impl->GetRootPane())
            {
                impl->GetRootPane()->WalkTree([&](const auto& pane) {
                    const auto handle = rootProcess(pane->GetTerminalControl());
                    if (!handle)
                    {
                        return;
                    }
                    if (const auto it = ports.find(GetProcessId(handle)); it != ports.end())
                    {
                        for (const auto port : it->second)
                        {
                            items.push_back({
                                .Scope = JumpScope::Terminals,
                                .Name = tab.Title() + L"  :" + to_hstring(port),
                                .Subtitle = subtitle,
                                .Icon = L"\xE968",
                                .Keywords = RS_(L"QuickJumpPort") + L" port localhost:" + to_hstring(port),
                                .Hint = to_hstring(port),
                                .Invoke = [weak, target = winrt::make_weak(tab), paneId = pane->Id()](auto, auto) {
                                    if (const auto page = weak.get())
                                    {
                                        if (const auto surface = target.get(); surface && page->FocusTab(surface) && paneId)
                                        {
                                            _GetTabImpl(surface)->FocusPane(*paneId);
                                        }
                                    }
                                },
                                .Identity = surfaceKey + L":" + to_hstring(port)
                            });
                        }
                    }
                });
            }
        }
        return items;
    }

    safe_void_coroutine TerminalPage::_LoadQuickJumpHistory(const uint64_t generation)
    {
        const auto weak = get_weak();
        const auto dispatcher = Dispatcher();
        co_await winrt::resume_background();

        // Read a bounded tail of the local title index, never the conversation transcripts.
        std::vector<JumpEntry> entries;
        try
        {
            const auto env = [](const wchar_t* key) {
                std::wstring value(GetEnvironmentVariableW(key, nullptr, 0), L'\0');
                const auto count = GetEnvironmentVariableW(key, value.data(), gsl::narrow_cast<DWORD>(value.size()));
                value.resize(count < value.size() ? count : 0);
                return value;
            };
            std::filesystem::path home{ env(L"CODEX_HOME") };
            if (home.empty())
            {
                home = std::filesystem::path{ env(L"USERPROFILE") } / L".codex";
            }
            std::ifstream file{ home / L"session_index.jsonl", std::ios::binary | std::ios::ate };
            if (!file)
            {
                co_return;
            }
            const std::streamoff end = file.tellg();
            if (end <= 0)
            {
                co_return;
            }
            const auto size = std::min<std::streamoff>(end, 128 * 1024);
            file.seekg(end - size);
            std::string data(static_cast<size_t>(size), '\0');
            file.read(data.data(), size);
            data.resize(static_cast<size_t>(file.gcount()));
            std::string_view remaining{ data };
            std::unordered_set<hstring> seen;
            while (!remaining.empty() && entries.size() < 40)
            {
                const auto newline = remaining.rfind('\n');
                const auto line = remaining.substr(newline == std::string_view::npos ? 0 : newline + 1);
                remaining = remaining.substr(0, newline == std::string_view::npos ? 0 : newline);
                if (line.empty() || line.size() > 4096)
                {
                    continue;
                }
                Windows::Data::Json::JsonObject object{ nullptr };
                if (!Windows::Data::Json::JsonObject::TryParse(to_hstring(line), object))
                {
                    continue;
                }
                const auto id = object.GetNamedString(L"id", L"");
                const auto title = object.GetNamedString(L"thread_name", L"");
                if (title.empty() || !WorkspaceAgentResume::IsValidCodexSessionId(id) || !seen.insert(id).second)
                {
                    continue;
                }
                entries.push_back({
                    .Scope = JumpScope::History,
                    .Name = title,
                    .Subtitle = object.GetNamedString(L"updated_at", L""),
                    .Icon = L"\xE81C",
                    .Keywords = L"历史 历程 歷程 会话 历史记录 Codex history " + title,
                    .Invoke = [weak, id](auto, auto) {
                        if (const auto page = weak.get())
                        {
                            if (const auto item = page->_WorkspaceItemForTab(page->_GetFocusedTab()))
                            {
                                AgentResumeInfo info{};
                                info.Version = WorkspaceAgentResume::CurrentVersion;
                                info.WorkspaceId = item.WorkspaceId();
                                info.Provider = L"codex";
                                info.SessionId = id;
                                info.WorkingDirectory = item.WorkingDirectory();
                                info.RequiresConfirmation = true;
                                page->_ResumeWorkspaceAgent(std::move(info));
                            }
                        }
                    },
                    .Preview = [id](auto) { return JumpPreview{ {}, RS_(L"QuickJumpResume") + L"\n\n" + id, {} }; }
                });
            }
        }
        CATCH_LOG()

        co_await wil::resume_foreground(dispatcher);
        if (const auto page = weak.get(); page && generation == page->_quickJumpGeneration)
        {
            if (const auto palette = page->CommandPaletteElement())
            {
                for (auto& entry : entries)
                {
                    entry.Subtitle = RS_(L"QuickJumpCodex") + L" · " + entry.Subtitle;
                }
                winrt::get_self<implementation::CommandPalette>(palette)->AppendQuickJumpHistory(std::move(entries));
            }
        }
    }
}
