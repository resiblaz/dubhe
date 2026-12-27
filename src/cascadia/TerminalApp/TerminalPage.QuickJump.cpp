// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"
#include "WorkspaceListeningPorts.h"
#include "CommandPalette.h"
#include "../../types/inc/utils.hpp"
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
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

        std::wstring compactSnippet(const std::wstring_view text, const size_t maxLength = 28)
        {
            std::wstring cleaned;
            cleaned.reserve(std::min(text.size(), maxLength + 1));
            for (const auto ch : text)
            {
                if (cleaned.size() >= maxLength)
                {
                    cleaned.push_back(L'\u2026');
                    break;
                }
                cleaned.push_back(ch < L' ' ? L' ' : ch);
            }
            return cleaned;
        }

        void copyTextToClipboard(const std::wstring_view text)
        {
            if (text.empty())
            {
                return;
            }
            Windows::ApplicationModel::DataTransfer::DataPackage package{};
            package.SetText(hstring{ text });
            Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
            Windows::ApplicationModel::DataTransfer::Clipboard::Flush();
        }
    }

    std::optional<SplitDirection> TerminalPage::_CanSplitQuickJumpTab(const winrt::com_ptr<Tab>& tabImpl) const
    {
        if (!tabImpl || *tabImpl == _settingsTab || *tabImpl == _agyAccountsTab)
        {
            return std::nullopt;
        }
        const Windows::Foundation::Size availableSpace{
            static_cast<float>(_tabContent.ActualWidth()),
            static_cast<float>(_tabContent.ActualHeight()),
        };
        if (const auto right = tabImpl->PreCalculateCanSplit(SplitDirection::Right, 0.5f, availableSpace))
        {
            return right;
        }
        return tabImpl->PreCalculateCanSplit(SplitDirection::Automatic, 0.5f, availableSpace);
    }

    JumpTerminalContext TerminalPage::_InspectQuickJumpTerminal() const
    {
        const auto tab = _GetFocusedTab();
        const auto tabImpl = _GetFocusedTabImpl();
        const auto control = _GetActiveControl();

        JumpTerminalInspectionInput input{};
        input.HasControl = static_cast<bool>(control);
        input.IsGlobalTab = tab && (tab == _settingsTab || tab == _agyAccountsTab);
        input.CanSplitPane = _CanSplitQuickJumpTab(tabImpl).has_value();

        if (!control)
        {
            return ClassifyTerminalForQuickJump(input);
        }

        input.Connected = control.ConnectionState() == TerminalConnection::ConnectionState::Connected;
        input.ReadOnly = control.ReadOnly();
        input.HasSelection = control.HasSelection();
        input.InputBroadcastActive = tab && tab.TabStatus() && tab.TabStatus().IsInputBroadcastActive();
        input.IsAtEmptyShellPrompt = control.IsAtEmptyShellPrompt();

        if (const auto handle = rootProcess(control))
        {
            wchar_t image[MAX_PATH]{};
            DWORD size = ARRAYSIZE(image);
            if (QueryFullProcessImageNameW(handle, 0, image, &size))
            {
                const auto executable = std::filesystem::path{ image }.filename().wstring();
                input.Shell = JumpDirectory::DetectShellKind(executable);
                input.ShellName = JumpDirectory::NormalizeShellName(executable, input.Shell);
            }

            if (const auto rootPid = GetProcessId(handle); rootPid != 0)
            {
                const auto pid = static_cast<uint32_t>(rootPid);
                const auto snapshot = WorkspaceListeningPorts::Query({ &pid, 1 });
                if (snapshot.Succeeded)
                {
                    if (const auto it = snapshot.ProcessActivities.find(pid); it != snapshot.ProcessActivities.end())
                    {
                        input.ProcessTreeQueried = true;
                        input.HasActiveChild = it->second.HasActiveChild;
                        input.ActiveProcessName = it->second.ActiveProcessName;
                    }
                }
            }
        }

        if (input.Connected && !input.IsGlobalTab && !input.ReadOnly && !input.HasSelection &&
            !input.InputBroadcastActive && input.Shell != JumpShellKind::Unknown &&
            input.Shell != JumpShellKind::Wsl && !input.IsAtEmptyShellPrompt &&
            (!input.ProcessTreeQueried || !input.HasActiveChild))
        {
            if (const auto history = control.CommandHistory())
            {
                input.CurrentCommandline = std::wstring{ history.CurrentCommandline() };
            }
        }

        return ClassifyTerminalForQuickJump(input);
    }

    bool TerminalPage::_CanJumpInPlace() const
    {
        return _InspectQuickJumpTerminal().CanCdInPlace();
    }

    safe_void_coroutine TerminalPage::_SendClearAndCdAsync(Control::TermControl control, std::wstring command)
    {
        if (!control || command.empty())
        {
            co_return;
        }
        const auto weakPage = get_weak();
        const auto weakControl = winrt::make_weak(control);
        const auto dispatcher = Dispatcher();

        // Cancel the pending line first and wait past ConPTY's Ctrl+C input flush window
        // before sending the cd command so cmd.exe/pwsh.exe never discard the follow-up bytes.
        control.SendInput(L"\x03");
        co_await winrt::resume_after(std::chrono::milliseconds{ 80 });
        co_await wil::resume_foreground(dispatcher);

        const auto page = weakPage.get();
        const auto target = weakControl.get();
        if (!page || !target || target.ReadOnly() ||
            target.ConnectionState() != TerminalConnection::ConnectionState::Connected)
        {
            co_return;
        }
        if (const auto active = page->_GetActiveControl(); active && active == target)
        {
            const auto live = page->_InspectQuickJumpTerminal();
            if (live.State == JumpInPlaceState::Busy || live.State == JumpInPlaceState::Unsupported)
            {
                co_return;
            }
            target.SendInput(hstring{ command });
        }
    }

    bool TerminalPage::_QuickJumpBookmarkCurrentDirectory()
    {
        const auto control = _GetActiveControl();
        const auto current = control ? JumpDirectory::Parse(control.WorkingDirectory()) : std::nullopt;
        if (!current || !Utils::IsValidDirectory(current->Path.c_str()))
        {
            return false;
        }
        const auto state = ApplicationState::SharedInstance();
        auto entries = strings(state.QuickJumpDirectories());
        for (const auto& value : entries)
        {
            if (const auto existing = JumpDirectory::Parse(value); existing && samePath(existing->Path, current->Path))
            {
                return false;
            }
        }
        entries.insert(entries.begin(), hstring{ current->Path });
        state.QuickJumpDirectories(single_threaded_vector(std::move(entries)));
        return true;
    }

    void TerminalPage::_QuickJumpEditCurrentDirectory()
    {
        const auto control = _GetActiveControl();
        const auto current = control ? JumpDirectory::Parse(control.WorkingDirectory()) : std::nullopt;
        if (current)
        {
            const auto state = ApplicationState::SharedInstance();
            for (const auto& value : strings(state.QuickJumpDirectories()))
            {
                if (const auto existing = JumpDirectory::Parse(value); existing && samePath(existing->Path, current->Path))
                {
                    _QuickJumpDirectory(hstring{ existing->Path }, JumpIntent::Edit, hstring{ existing->Alias });
                    return;
                }
            }
        }
        _QuickJumpDirectory({}, JumpIntent::Edit);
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
        if (intent == JumpIntent::CopyCommand)
        {
            if (!directory)
            {
                return;
            }
            try
            {
                const auto context = _InspectQuickJumpTerminal();
                const auto copyShell = context.Shell != JumpShellKind::Unknown ? context.Shell : JumpShellKind::PowerShell;
                auto command = directory->CdCommandForShell(copyShell, true);
                if (command.empty() && copyShell != JumpShellKind::PowerShell)
                {
                    command = directory->CdCommandForShell(JumpShellKind::PowerShell, true);
                }
                copyTextToClipboard(command);
            }
            CATCH_LOG()
            return;
        }

        if (!directory || !Utils::IsValidDirectory(directory->Path.c_str()))
        {
            _ShowControlNoticeDialog(RS_(L"QuickJumpTitle"), RS_(L"QuickJumpInvalid"));
            return;
        }

        const auto openSplitOrNewTab = [&](const hstring& targetPath) {
            NewTerminalArgs args;
            args.StartingDirectory(targetPath);
            const auto tab = _GetFocusedTab();
            const auto tabImpl = _GetFocusedTabImpl();
            if (const auto splitDir = _CanSplitQuickJumpTab(tabImpl))
            {
                const auto workspace = _WorkspaceItemForTab(tab);
                const auto workspaceId = workspace ? workspace.WorkspaceId() : guid{};
                if (auto pane = _MakePane(args, nullptr, nullptr, true, workspaceId))
                {
                    _SplitPane(tabImpl, *splitDir, 0.5f, std::move(pane), workspaceId);
                    return true;
                }
                return false;
            }
            THROW_IF_FAILED(_OpenNewTab(args));
            return true;
        };

        try
        {
            if (intent == JumpIntent::Open || intent == JumpIntent::ClearAndJump)
            {
                const auto context = _InspectQuickJumpTerminal();
                const auto control = _GetActiveControl();
                const auto command = context.Shell != JumpShellKind::Unknown ? directory->CdCommandForShell(context.Shell, false) : std::wstring{};

                if (control && !command.empty() && context.CanCdInPlace())
                {
                    if (const auto previous = JumpDirectory::Parse(control.WorkingDirectory()))
                    {
                        rememberDirectory(hstring{ previous->Path });
                    }
                    control.SendInput(hstring{ command });
                    rememberDirectory(path);
                    return;
                }
                if (intent == JumpIntent::ClearAndJump && control && !command.empty() && context.CanClearAndCd())
                {
                    if (const auto previous = JumpDirectory::Parse(control.WorkingDirectory()))
                    {
                        rememberDirectory(hstring{ previous->Path });
                    }
                    _SendClearAndCdAsync(control, command);
                    rememberDirectory(path);
                    return;
                }
                if (!openSplitOrNewTab(path))
                {
                    return;
                }
            }
            else if (intent == JumpIntent::SplitPane)
            {
                if (!openSplitOrNewTab(path))
                {
                    return;
                }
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

        // Snapshot active terminal state once per QuickJump session so moving
        // selection across directory rows stays instant with zero Win32 polling.
        const auto terminalContext = _InspectQuickJumpTerminal();

        const auto makeDirectoryPreview = [terminalContext](const JumpDirectory& parsedDir, const hstring& path) {
            JumpPreview preview;
            const auto displayShell = terminalContext.Shell != JumpShellKind::Unknown ? terminalContext.Shell : JumpShellKind::PowerShell;
            const auto shellLabel = !terminalContext.ShellName.empty() ?
                                        terminalContext.ShellName :
                                        std::wstring{ JumpDirectory::ShellDisplayName(displayShell) };
            const auto sendCmd = terminalContext.CanCdInPlace() ?
                                     parsedDir.CdCommandForShell(terminalContext.Shell, false) :
                                     std::wstring{};
            auto previewCmd = parsedDir.CdCommandForShell(displayShell, true);
            if (previewCmd.empty() && displayShell != JumpShellKind::PowerShell)
            {
                previewCmd = parsedDir.CdCommandForShell(JumpShellKind::PowerShell, true);
            }
            preview.CommandPreview = hstring{ previewCmd };

            const bool canCdThisDir = terminalContext.CanCdInPlace() && !sendCmd.empty();
            const bool canClearThisDir = terminalContext.CanClearAndCd() &&
                                         !parsedDir.CdCommandForShell(terminalContext.Shell, false).empty();
            preview.CanClearAndCd = canClearThisDir;

            if (canCdThisDir)
            {
                preview.StatusTone = JumpStatusTone::Ready;
                preview.StatusBadge = hstring{ RS_fmt(L"QuickJumpStatusReady", shellLabel) };
                preview.Details = path + L"\n\n" + hstring{ RS_fmt(L"QuickJumpInPlaceShell", shellLabel) };
                preview.PrimaryActionLabel = RS_(L"QuickJumpCdInPlace");
                preview.PrimaryActionAccent = true;
                return preview;
            }

            preview.StatusTone = JumpStatusTone::Warning;
            preview.PrimaryActionLabel = terminalContext.CanSplitPane ? RS_(L"QuickJumpOpenSplit") : RS_(L"QuickJumpOpenTabAction");
            preview.PrimaryActionAccent = false;

            if (canClearThisDir)
            {
                const auto draft = compactSnippet(terminalContext.DraftText);
                preview.StatusBadge = RS_(L"QuickJumpStatusDraft");
                preview.Details = path + L"\n\n" +
                                  hstring{ terminalContext.CanSplitPane ? RS_fmt(L"QuickJumpDraftSplit", draft) : RS_fmt(L"QuickJumpDraftNewTab", draft) };
            }
            else if (terminalContext.State == JumpInPlaceState::Busy)
            {
                if (!terminalContext.ActiveProcessName.empty())
                {
                    preview.StatusBadge = hstring{ RS_fmt(L"QuickJumpStatusBusy", terminalContext.ActiveProcessName) };
                    preview.Details = path + L"\n\n" +
                                      hstring{ terminalContext.CanSplitPane ? RS_fmt(L"QuickJumpBusySplit", terminalContext.ActiveProcessName) : RS_fmt(L"QuickJumpBusyNewTab", terminalContext.ActiveProcessName) };
                }
                else
                {
                    preview.StatusBadge = RS_(L"QuickJumpStatusBusyGeneric");
                    preview.Details = path + L"\n\n" +
                                      (terminalContext.CanSplitPane ? RS_(L"QuickJumpSplitFallback") : RS_(L"QuickJumpNewTab"));
                }
            }
            else
            {
                preview.StatusBadge = RS_(L"QuickJumpStatusUnsupported");
                preview.Details = path + L"\n\n" +
                                  (terminalContext.CanSplitPane ? RS_(L"QuickJumpSplitFallback") : RS_(L"QuickJumpNewTab"));
            }
            return preview;
        };

        const auto state = ApplicationState::SharedInstance();
        const auto recentRaw = strings(state.QuickJumpRecentDirectories());
        {
            const auto control = _GetActiveControl();
            const auto currentCwd = control ? std::wstring{ control.WorkingDirectory() } : std::wstring{};
            std::vector<std::wstring> recentList;
            recentList.reserve(recentRaw.size());
            for (const auto& r : recentRaw)
            {
                recentList.emplace_back(r);
            }
            if (const auto previousDir = FindPreviousJumpDirectory(currentCwd, recentList);
                previousDir && Utils::IsValidDirectory(previousDir->Path.c_str()))
            {
                const hstring prevPath{ previousDir->Path };
                const auto parsedPrev = *previousDir;
                const auto leaf = std::filesystem::path{ previousDir->Path }.filename().wstring();
                const auto displayLeaf = leaf.empty() ? previousDir->Path : leaf;
                items.push_back({
                    .Scope = JumpScope::Directories,
                    .Name = hstring{ RS_fmt(L"QuickJumpPrevDirName", displayLeaf) },
                    .Subtitle = prevPath,
                    .Icon = L"\xE72B",
                    .Keywords = L"- prev back previous cd 上一个目录 返回上一目录 fanhui shangyimulu " + prevPath,
                    .Hint = L"-",
                    .Invoke = [weak, prevPath](auto intent, auto) {
                        if (const auto page = weak.get())
                        {
                            page->_QuickJumpDirectory(prevPath, intent, {});
                        }
                    },
                    .Preview = [makeDirectoryPreview, parsedPrev, prevPath](auto) {
                        return makeDirectoryPreview(parsedPrev, prevPath);
                    },
                    .Directory = true,
                    .Favorite = false,
                    .PreviousDirectory = true,
                    .Identity = L"prev:" + prevPath
                });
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
            const auto parsedDir = *directory;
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
                .Preview = [makeDirectoryPreview, parsedDir, path](auto) {
                    return makeDirectoryPreview(parsedDir, path);
                },
                .Directory = true,
                .Favorite = favorite,
                .Identity = path
            });
        };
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
        for (const auto& path : recentRaw)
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
