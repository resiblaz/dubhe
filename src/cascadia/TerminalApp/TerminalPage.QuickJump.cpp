// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"
#include "WorkspaceListeningPorts.h"
#include "CommandPalette.h"
#include "../../types/inc/utils.hpp"
#include <shellapi.h>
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

        int64_t currentEpochSec() noexcept
        {
            return std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                .count();
        }

        void rememberDirectory(const hstring& path)
        {
            const auto state = ApplicationState::SharedInstance();
            const auto raw = strings(state.QuickJumpRecentDirectories());
            std::vector<std::wstring> entries;
            entries.reserve(raw.size() + 1);
            for (const auto& item : raw)
            {
                entries.emplace_back(item);
            }
            if (!RecordQuickJumpFrecency(entries, path, currentEpochSec()))
            {
                return;
            }
            std::vector<hstring> updated;
            updated.reserve(entries.size());
            for (const auto& item : entries)
            {
                updated.emplace_back(item);
            }
            state.QuickJumpRecentDirectories(single_threaded_vector(std::move(updated)));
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

        std::vector<std::wstring> loadRawAgentPresetState(bool& hasStoredValue)
        {
            const auto stored = ApplicationState::SharedInstance().QuickJumpAgentPresets();
            hasStoredValue = static_cast<bool>(stored);
            std::vector<std::wstring> raw;
            if (stored)
            {
                raw.reserve(stored.Size());
                for (const auto& item : stored)
                {
                    raw.emplace_back(item);
                }
            }
            return raw;
        }

        std::vector<JumpAgentPreset> loadAgentPresets()
        {
            bool hasStored = false;
            const auto raw = loadRawAgentPresetState(hasStored);
            return ParseStoredAgentPresets(raw, hasStored);
        }

        void saveAgentPresets(const std::vector<JumpAgentPreset>& presets)
        {
            bool hasStored = false;
            const auto existingRaw = loadRawAgentPresetState(hasStored);
            const auto merged = BuildStoredAgentPresetsState(presets, existingRaw);
            std::vector<hstring> serialized;
            serialized.reserve(merged.size());
            for (const auto& item : merged)
            {
                serialized.emplace_back(item);
            }
            ApplicationState::SharedInstance().QuickJumpAgentPresets(single_threaded_vector(std::move(serialized)));
        }

        void rememberDirectoryAgent(const std::wstring_view dirPath, const std::wstring_view presetId)
        {
            if (dirPath.empty() || presetId.empty())
            {
                return;
            }
            bool hasStored = false;
            auto raw = loadRawAgentPresetState(hasStored);
            if (!RecordDirectoryAgentMemory(raw, dirPath, presetId))
            {
                return;
            }
            std::vector<hstring> updated;
            updated.reserve(raw.size());
            for (const auto& item : raw)
            {
                updated.emplace_back(item);
            }
            ApplicationState::SharedInstance().QuickJumpAgentPresets(single_threaded_vector(std::move(updated)));
        }

        struct PermOptionDef
        {
            std::wstring_view Id;
            std::wstring_view LabelKey;
        };

        std::vector<PermOptionDef> permissionOptionsForProvider(const std::wstring_view provider)
        {
            if (provider == L"claude")
            {
                return {
                    { L"skip", L"QuickJumpAgentPermClaudeSkip" },
                    { L"acceptEdits", L"QuickJumpAgentPermClaudeAcceptEdits" },
                    { L"default", L"QuickJumpAgentPermDefault" },
                };
            }
            if (provider == L"codex")
            {
                return {
                    { L"full-auto", L"QuickJumpAgentPermCodexFullAuto" },
                    { L"yolo", L"QuickJumpAgentPermCodexYolo" },
                    { L"default", L"QuickJumpAgentPermDefault" },
                };
            }
            if (provider == L"dsh")
            {
                return {
                    { L"auto", L"QuickJumpAgentPermDshAuto" },
                    { L"danger", L"QuickJumpAgentPermDshDanger" },
                    { L"default", L"QuickJumpAgentPermDefault" },
                };
            }
            return {
                { L"skip", L"QuickJumpAgentPermAgySkip" },
                { L"auto", L"QuickJumpAgentPermAgyAuto" },
                { L"default", L"QuickJumpAgentPermDefault" },
            };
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

    bool TerminalPage::_ReorderQuickJumpBookmark(const hstring& path, const int delta)
    {
        const auto state = ApplicationState::SharedInstance();
        const auto raw = strings(state.QuickJumpDirectories());
        std::vector<std::wstring> entries;
        entries.reserve(raw.size());
        for (const auto& item : raw)
        {
            entries.emplace_back(item);
        }
        if (!ReorderJumpDirectoryBookmark(entries, path, delta))
        {
            return false;
        }
        std::vector<hstring> updated;
        updated.reserve(entries.size());
        for (const auto& item : entries)
        {
            updated.emplace_back(item);
        }
        state.QuickJumpDirectories(single_threaded_vector(std::move(updated)));
        return true;
    }

    void TerminalPage::_RecordQuickJumpDirectoryVisit(const hstring& path)
    {
        const auto parsed = JumpDirectory::Parse(path);
        if (!parsed)
        {
            return;
        }
        const auto nowSec = currentEpochSec();
        if (samePath(_lastRecordedJumpDir, parsed->Path) && (nowSec - _lastRecordedJumpDirSec) < 3)
        {
            return;
        }
        if (!Utils::IsValidDirectory(parsed->Path.c_str()))
        {
            return;
        }
        _lastRecordedJumpDir = parsed->Path;
        _lastRecordedJumpDirSec = nowSec;
        rememberDirectory(hstring{ parsed->Path });
    }

    bool TerminalPage::_ReorderQuickJumpAgentPreset(const hstring& presetId, const int delta)
    {
        auto presets = loadAgentPresets();
        if (!JumpAgentPreset::ReorderPresets(presets, presetId, delta))
        {
            return false;
        }
        saveAgentPresets(presets);
        return true;
    }

    safe_void_coroutine TerminalPage::_OpenAgentPresetEditor(const hstring presetId)
    {
        const auto presenter = _dialogPresenter.get();
        if (!presenter)
        {
            co_return;
        }

        auto presets = loadAgentPresets();
        std::optional<JumpAgentPreset> existing;
        for (const auto& p : presets)
        {
            if (p.Id == presetId)
            {
                existing = p;
                break;
            }
        }

        const auto weakThis = get_weak();
        Controls::StackPanel form;
        form.Spacing(10);
        form.MinWidth(420);

        auto addLabel = [&](const hstring& text) {
            Controls::TextBlock tb;
            tb.Text(text);
            tb.FontSize(12);
            tb.Opacity(0.8);
            form.Children().Append(tb);
        };

        addLabel(RS_(L"QuickJumpAgentFieldName"));
        Controls::TextBox nameBox;
        nameBox.PlaceholderText(RS_(L"QuickJumpAgentFieldNameHint"));
        if (existing)
        {
            nameBox.Text(hstring{ existing->Name });
        }
        form.Children().Append(nameBox);

        addLabel(RS_(L"QuickJumpAgentFieldProvider"));
        Controls::ComboBox providerCombo;
        providerCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
        constexpr std::array<std::pair<std::wstring_view, std::wstring_view>, 4> providers{ {
            { L"agy", L"AGY (Antigravity CLI)" },
            { L"claude", L"Claude Code" },
            { L"codex", L"Codex CLI" },
            { L"dsh", L"DSH (DeepSeek Harness)" },
        } };
        int initialProvIdx = 0;
        for (size_t i = 0; i < providers.size(); ++i)
        {
            Controls::ComboBoxItem item;
            item.Content(box_value(hstring{ providers[i].second }));
            item.Tag(box_value(hstring{ providers[i].first }));
            providerCombo.Items().Append(item);
            if (existing && existing->Provider == providers[i].first)
            {
                initialProvIdx = static_cast<int>(i);
            }
        }
        providerCombo.SelectedIndex(initialProvIdx);
        form.Children().Append(providerCombo);

        addLabel(RS_(L"QuickJumpAgentFieldPerm"));
        Controls::ComboBox permCombo;
        permCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
        form.Children().Append(permCombo);

        addLabel(RS_(L"QuickJumpAgentFieldTarget"));
        Controls::ComboBox targetCombo;
        targetCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
        const std::array<std::pair<JumpAgentTarget, hstring>, 4> targets{ {
            { JumpAgentTarget::Smart, RS_(L"QuickJumpAgentTargetSmart") },
            { JumpAgentTarget::SplitPane, RS_(L"QuickJumpAgentTargetSplit") },
            { JumpAgentTarget::NewTab, RS_(L"QuickJumpAgentTargetTab") },
            { JumpAgentTarget::NewWorkspace, RS_(L"QuickJumpAgentTargetWorkspace") },
        } };
        int initialTargetIdx = 0;
        for (size_t i = 0; i < targets.size(); ++i)
        {
            Controls::ComboBoxItem item;
            item.Content(box_value(targets[i].second));
            item.Tag(box_value(static_cast<int>(targets[i].first)));
            targetCombo.Items().Append(item);
            if (existing && existing->Target == targets[i].first)
            {
                initialTargetIdx = static_cast<int>(i);
            }
        }
        targetCombo.SelectedIndex(initialTargetIdx);
        form.Children().Append(targetCombo);

        addLabel(RS_(L"QuickJumpAgentFieldDir"));
        Controls::TextBox dirBox;
        dirBox.PlaceholderText(RS_(L"QuickJumpAgentFieldDirHint"));
        if (existing && !existing->WorkingDirectory.empty())
        {
            dirBox.Text(hstring{ existing->WorkingDirectory });
        }
        form.Children().Append(dirBox);

        addLabel(RS_(L"QuickJumpAgentFieldExtra"));
        Controls::TextBox extraBox;
        extraBox.PlaceholderText(L"--model ...");
        if (existing && !existing->ExtraArgs.empty())
        {
            extraBox.Text(hstring{ existing->ExtraArgs });
        }
        form.Children().Append(extraBox);

        addLabel(RS_(L"QuickJumpAgentFieldPreview"));
        Controls::Border previewBorder;
        previewBorder.Padding({ 10, 8, 10, 8 });
        previewBorder.CornerRadius({ 6, 6, 6, 6 });
        previewBorder.BorderThickness({ 1, 1, 1, 1 });
        previewBorder.BorderBrush(Media::SolidColorBrush{ Windows::UI::Color{ 48, 255, 255, 255 } });
        previewBorder.Background(Media::SolidColorBrush{ Windows::UI::Color{ 180, 10, 14, 22 } });
        Controls::TextBlock previewText;
        previewText.FontFamily(Media::FontFamily{ L"Consolas" });
        previewText.FontSize(12);
        previewText.TextWrapping(TextWrapping::Wrap);
        previewText.Foreground(Media::SolidColorBrush{ Windows::UI::Color{ 255, 246, 211, 139 } });
        previewBorder.Child(previewText);
        form.Children().Append(previewBorder);

        Controls::TextBlock errorText;
        errorText.FontSize(12);
        errorText.Foreground(Media::SolidColorBrush{ Windows::UI::Color{ 255, 255, 138, 138 } });
        errorText.TextWrapping(TextWrapping::Wrap);
        errorText.Visibility(Visibility::Collapsed);
        form.Children().Append(errorText);

        auto selectedProvider = [&]() -> std::wstring {
            if (const auto item = providerCombo.SelectedItem().try_as<Controls::ComboBoxItem>())
            {
                return std::wstring{ unbox_value<hstring>(item.Tag()) };
            }
            return L"agy";
        };

        auto selectedPerm = [&]() -> std::wstring {
            if (const auto item = permCombo.SelectedItem().try_as<Controls::ComboBoxItem>())
            {
                return std::wstring{ unbox_value<hstring>(item.Tag()) };
            }
            return L"default";
        };

        auto selectedTarget = [&]() -> JumpAgentTarget {
            if (const auto item = targetCombo.SelectedItem().try_as<Controls::ComboBoxItem>())
            {
                return static_cast<JumpAgentTarget>(unbox_value<int>(item.Tag()));
            }
            return JumpAgentTarget::Smart;
        };

        auto updatePreview = [&]() {
            JumpAgentPreset draft{};
            draft.Provider = selectedProvider();
            draft.PermissionMode = selectedPerm();
            draft.ExtraArgs = std::wstring{ extraBox.Text() };
            previewText.Text(hstring{ draft.PreviewCommand() });
        };

        auto populatePerms = [&](const std::wstring_view preferredPerm) {
            permCombo.Items().Clear();
            const auto opts = permissionOptionsForProvider(selectedProvider());
            int pick = 0;
            for (size_t i = 0; i < opts.size(); ++i)
            {
                Controls::ComboBoxItem item;
                item.Content(box_value(RS_(hstring{ opts[i].LabelKey })));
                item.Tag(box_value(hstring{ opts[i].Id }));
                permCombo.Items().Append(item);
                if (!preferredPerm.empty() && opts[i].Id == preferredPerm)
                {
                    pick = static_cast<int>(i);
                }
            }
            permCombo.SelectedIndex(pick);
            updatePreview();
        };

        populatePerms(existing ? std::wstring_view{ existing->PermissionMode } : std::wstring_view{});
        providerCombo.SelectionChanged([&](auto&&, auto&&) { populatePerms({}); });
        permCombo.SelectionChanged([&](auto&&, auto&&) { updatePreview(); });
        extraBox.TextChanged([&](auto&&, auto&&) { updatePreview(); });

        Controls::ScrollViewer scroller;
        scroller.VerticalScrollBarVisibility(Controls::ScrollBarVisibility::Auto);
        scroller.Content(form);

        Controls::ContentDialog dialog{};
        dialog.Title(box_value(existing ? RS_(L"QuickJumpAgentEditTitle") : RS_(L"QuickJumpAgentNewTitle")));
        dialog.Content(scroller);
        dialog.PrimaryButtonText(RS_(L"WorkspaceSidebar_RenameDialogSave"));
        dialog.CloseButtonText(RS_(L"WorkspaceSidebar_RenameDialogCancel"));
        dialog.DefaultButton(Controls::ContentDialogButton::Primary);

        JumpAgentPreset resultPreset{};
        bool saved = false;
        dialog.PrimaryButtonClick([&](auto&&, const Controls::ContentDialogButtonClickEventArgs& args) {
            errorText.Visibility(Visibility::Collapsed);
            const auto prov = selectedProvider();
            const auto perm = selectedPerm();
            const auto rawDir = std::wstring{ dirBox.Text() };
            std::wstring parsedDirPath;
            if (!rawDir.empty())
            {
                const auto parsedDir = JumpDirectory::Parse(rawDir);
                if (!parsedDir || !Utils::IsValidDirectory(parsedDir->Path.c_str()))
                {
                    errorText.Text(RS_(L"QuickJumpInvalid"));
                    errorText.Visibility(Visibility::Visible);
                    args.Cancel(true);
                    return;
                }
                parsedDirPath = parsedDir->Path;
            }
            const auto rawExtra = std::wstring{ extraBox.Text() };
            if (!rawExtra.empty() && !JumpAgentPreset::IsSafeExtraArgs(rawExtra))
            {
                errorText.Text(RS_(L"QuickJumpAgentInvalidExtra"));
                errorText.Visibility(Visibility::Visible);
                args.Cancel(true);
                return;
            }

            auto label = JumpAgentPreset::SanitizeLabel(nameBox.Text());
            if (label.empty())
            {
                label = WorkspaceAgentResume::ProviderDisplayName(prov) + L" · " + std::wstring{ perm };
            }
            resultPreset = JumpAgentPreset{
                .Id = existing ? existing->Id : (L"custom:" + std::to_wstring(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count())),
                .Name = std::move(label),
                .Provider = prov,
                .PermissionMode = perm,
                .Target = selectedTarget(),
                .WorkingDirectory = std::move(parsedDirPath),
                .ExtraArgs = JumpAgentPreset::SanitizeExtraArgs(rawExtra),
            };
            saved = true;
        });

        if (co_await presenter.ShowDialog(dialog) != Controls::ContentDialogResult::Primary || !saved)
        {
            co_return;
        }

        if (const auto page = weakThis.get())
        {
            auto latest = loadAgentPresets();
            bool replaced = false;
            for (auto& item : latest)
            {
                if (item.Id == resultPreset.Id)
                {
                    item = resultPreset;
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
            {
                latest.insert(latest.begin(), std::move(resultPreset));
            }
            saveAgentPresets(latest);
        }
    }

    void TerminalPage::_QuickJumpAgentPreset(const hstring& presetId, const JumpIntent intent, const hstring& directoryOverride)
    {
        if (intent == JumpIntent::Edit)
        {
            _OpenAgentPresetEditor(presetId);
            return;
        }

        auto presets = loadAgentPresets();
        if (intent == JumpIntent::Remove)
        {
            std::erase_if(presets, [&](const auto& p) { return p.Id == presetId; });
            saveAgentPresets(presets);
            return;
        }

        const auto it = std::find_if(presets.begin(), presets.end(), [&](const auto& p) { return p.Id == presetId; });
        if (it == presets.end())
        {
            return;
        }
        const auto preset = *it;

        const auto activeControl = _GetActiveControl();
        const auto activeCwd = activeControl ? JumpDirectory::Parse(activeControl.WorkingDirectory()) : std::nullopt;

        std::wstring targetDir;
        if (!directoryOverride.empty())
        {
            const auto parsedOverride = JumpDirectory::Parse(directoryOverride);
            if (!parsedOverride || !Utils::IsValidDirectory(parsedOverride->Path.c_str()))
            {
                _ShowControlNoticeDialog(RS_(L"QuickJumpAgentTitle"), RS_(L"QuickJumpInvalid"));
                return;
            }
            targetDir = parsedOverride->Path;
        }
        else if (!preset.WorkingDirectory.empty())
        {
            if (!Utils::IsValidDirectory(preset.WorkingDirectory.c_str()))
            {
                _ShowControlNoticeDialog(RS_(L"QuickJumpAgentTitle"), RS_(L"QuickJumpInvalid"));
                return;
            }
            targetDir = preset.WorkingDirectory;
        }
        else if (activeCwd && Utils::IsValidDirectory(activeCwd->Path.c_str()))
        {
            targetDir = activeCwd->Path;
        }

        const bool sameDir = targetDir.empty() || (activeCwd && samePath(activeCwd->Path, targetDir));
        const bool needCd = !sameDir && !targetDir.empty();

        if (intent == JumpIntent::CopyCommand)
        {
            try
            {
                const auto ctx = _InspectQuickJumpTerminal();
                copyTextToClipboard(preset.PreviewCommandInDirectory(ctx.Shell, targetDir, needCd));
            }
            CATCH_LOG()
            return;
        }

        const auto effectiveTarget =
            intent == JumpIntent::SplitPane ? JumpAgentTarget::SplitPane :
            intent == JumpIntent::NewTab ? JumpAgentTarget::NewTab :
            intent == JumpIntent::NewWorkspace ? JumpAgentTarget::NewWorkspace :
            preset.Target;

        try
        {
            if (effectiveTarget == JumpAgentTarget::Smart)
            {
                const auto ctx = _InspectQuickJumpTerminal();
                const auto inPlaceCmd = ctx.CanCdInPlace() ?
                                            preset.InPlaceCommandForShellInDirectory(ctx.Shell, targetDir, needCd) :
                                            std::wstring{};
                if (activeControl && !inPlaceCmd.empty())
                {
                    if (needCd && activeCwd)
                    {
                        rememberDirectory(hstring{ activeCwd->Path });
                    }
                    activeControl.SendInput(hstring{ inPlaceCmd });
                    if (!targetDir.empty())
                    {
                        rememberDirectory(hstring{ targetDir });
                        rememberDirectoryAgent(targetDir, preset.Id);
                    }
                    return;
                }
            }

            const auto cliPath = WorkspaceAgentResume::ResolveAgentCliPath(preset.Provider, false);
            const auto providerName = WorkspaceAgentResume::ProviderDisplayName(preset.Provider);
            if (cliPath.empty())
            {
                _ShowControlNoticeDialog(
                    hstring{ RS_fmt(L"WorkspaceSidebar_AgentCliMissingProviderTitle", providerName) },
                    hstring{ RS_fmt(L"WorkspaceSidebar_AgentCliMissingProviderBody", providerName) });
                return;
            }

            const auto defaultProfile = _settings.FindProfile(_currentWindowSettings().DefaultProfile());
            const auto defaultShellCommandline = defaultProfile && !defaultProfile.Commandline().empty() ?
                                                     defaultProfile.Commandline() :
                                                     hstring{ L"pwsh.exe" };
            const auto proxyEnv = WorkspaceProxyConfig::ToEnvironmentMap(
                WorkspaceProxyConfig::ResolveForAgent(
                    WorkspaceProxyConfig::CaptureFromGlobalSettings(_settings.GlobalSettings()),
                    preset.Provider));
            const auto launchCommandline = WorkspaceAgentResume::BuildAgentPresetLaunchCommandline(
                preset.Provider,
                preset.CliFlags(),
                preset.DshPermissionEnvValue(),
                defaultShellCommandline,
                cliPath,
                proxyEnv);
            if (launchCommandline.empty())
            {
                _ShowControlNoticeDialog(
                    RS_(L"QuickJumpAgentTitle"),
                    hstring{ RS_fmt(L"WorkspaceSidebar_AgentCliMissingProviderBody", providerName) });
                return;
            }

            NewTerminalArgs args{};
            args.Commandline(launchCommandline);
            args.Elevate(false);
            if (!targetDir.empty())
            {
                args.StartingDirectory(hstring{ targetDir });
            }

            bool launched = false;
            if (effectiveTarget == JumpAgentTarget::NewWorkspace)
            {
                const auto id = _ReserveWorkspaceIdForNewTab();
                if (auto pane = _MakePane(args, nullptr, nullptr, true, id))
                {
                    _CreateNewTabFromPane(std::move(pane), -1, id);
                    launched = true;
                }
            }
            else if (effectiveTarget == JumpAgentTarget::NewTab)
            {
                THROW_IF_FAILED(_OpenNewTab(args));
                launched = true;
            }
            else
            {
                const auto tab = _GetFocusedTab();
                const auto tabImpl = _GetFocusedTabImpl();
                if (const auto splitDir = _CanSplitQuickJumpTab(tabImpl))
                {
                    const auto workspace = _WorkspaceItemForTab(tab);
                    const auto workspaceId = workspace ? workspace.WorkspaceId() : guid{};
                    if (auto pane = _MakePane(args, nullptr, nullptr, true, workspaceId))
                    {
                        _SplitPane(tabImpl, *splitDir, 0.5f, std::move(pane), workspaceId);
                        launched = true;
                    }
                }
                else
                {
                    THROW_IF_FAILED(_OpenNewTab(args));
                    launched = true;
                }
            }

            if (launched && !targetDir.empty())
            {
                rememberDirectory(hstring{ targetDir });
                rememberDirectoryAgent(targetDir, preset.Id);
            }
        }
        catch (...)
        {
            LOG_CAUGHT_EXCEPTION();
            _ShowControlNoticeDialog(RS_(L"QuickJumpAgentTitle"), RS_(L"QuickJumpInvalid"));
        }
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

        if (intent == JumpIntent::OpenExplorer)
        {
            ShellExecuteW(nullptr, L"open", directory->Path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
        // selection across directory/agent rows stays instant with zero Win32 polling.
        const auto terminalContext = _InspectQuickJumpTerminal();
        const auto activeControl = _GetActiveControl();
        const auto activeCwd = activeControl ? JumpDirectory::Parse(activeControl.WorkingDirectory()) : std::nullopt;

        bool hasStoredAgentState = false;
        const auto rawAgentState = loadRawAgentPresetState(hasStoredAgentState);
        const auto loadedPresets = ParseStoredAgentPresets(rawAgentState, hasStoredAgentState);
        std::unordered_map<std::wstring, std::wstring> presetNamesById;
        presetNamesById.reserve(loadedPresets.size());
        for (const auto& preset : loadedPresets)
        {
            presetNamesById.emplace(preset.Id, preset.Name);
        }

        const auto lookupRememberedAgent = [&](const std::wstring_view dirPath) -> std::pair<hstring, hstring> {
            if (const auto rememberedId = FindRememberedAgentForDirectory(rawAgentState, dirPath))
            {
                if (const auto found = presetNamesById.find(*rememberedId); found != presetNamesById.end())
                {
                    return { hstring{ *rememberedId }, hstring{ found->second } };
                }
            }
            return {};
        };

        const auto buildPresetPreview = [terminalContext, activeCwd](
                                            const JumpAgentPreset& preset,
                                            const std::wstring& providerName,
                                            const std::wstring_view dirOverride) -> JumpPreview {
            JumpPreview preview;
            const auto risk = preset.Risk();
            preview.StatusTone = risk == JumpAgentRisk::Danger ? JumpStatusTone::Danger :
                                 risk == JumpAgentRisk::Auto ? JumpStatusTone::Warning :
                                 JumpStatusTone::Ready;
            preview.StatusBadge = risk == JumpAgentRisk::Danger ? RS_(L"QuickJumpAgentBadgeDanger") :
                                  risk == JumpAgentRisk::Auto ? RS_(L"QuickJumpAgentBadgeAuto") :
                                  RS_(L"QuickJumpAgentBadgeSafe");

            const std::wstring resolvedDirPath = !dirOverride.empty() ? std::wstring{ dirOverride } :
                                                 !preset.WorkingDirectory.empty() ? preset.WorkingDirectory :
                                                 (activeCwd ? activeCwd->Path : std::wstring{});
            const bool sameDir = resolvedDirPath.empty() ||
                                 (activeCwd && samePath(activeCwd->Path, resolvedDirPath));
            const bool needCd = !sameDir && !resolvedDirPath.empty();
            const bool willRunInPlace = preset.Target == JumpAgentTarget::Smart &&
                                        terminalContext.CanCdInPlace() &&
                                        !preset.InPlaceCommandForShellInDirectory(terminalContext.Shell, resolvedDirPath, needCd).empty();

            preview.CommandPreview = hstring{ preset.PreviewCommandInDirectory(terminalContext.Shell, resolvedDirPath, willRunInPlace && needCd) };

            hstring modeDesc;
            if (willRunInPlace)
            {
                preview.PrimaryActionLabel = RS_(L"QuickJumpAgentRunInPlace");
                preview.PrimaryActionAccent = true;
                modeDesc = needCd ? RS_(L"QuickJumpAgentModeCdAndRun") : RS_(L"QuickJumpAgentModeInPlace");
            }
            else if (preset.Target == JumpAgentTarget::NewWorkspace)
            {
                preview.PrimaryActionLabel = RS_(L"QuickJumpAgentRunWorkspace");
                modeDesc = RS_(L"QuickJumpAgentTargetWorkspace");
            }
            else if (preset.Target == JumpAgentTarget::NewTab || !terminalContext.CanSplitPane)
            {
                preview.PrimaryActionLabel = RS_(L"QuickJumpAgentRunTab");
                modeDesc = RS_(L"QuickJumpAgentTargetTab");
            }
            else
            {
                preview.PrimaryActionLabel = RS_(L"QuickJumpAgentRunSplit");
                modeDesc = RS_(L"QuickJumpAgentTargetSplit");
            }

            const auto resolvedDir = !resolvedDirPath.empty() ?
                                         hstring{ resolvedDirPath } :
                                         RS_(L"QuickJumpAgentDirCurrent");
            const auto footerTip = !dirOverride.empty() ?
                                       RS_(L"QuickJumpChainMemoryTip") :
                                       (RS_(L"QuickJumpAgentTabDirTip") + L"  ·  " + RS_(L"QuickJumpDirReorderTip"));
            preview.Details = hstring{ RS_fmt(L"QuickJumpAgentPreviewDetails", providerName, resolvedDir, modeDesc) } +
                              L"\n\n" + footerTip;
            return preview;
        };

        for (const auto& preset : loadedPresets)
        {
            const hstring presetId{ preset.Id };
            const hstring provider{ preset.Provider };
            const auto providerName = WorkspaceAgentResume::ProviderDisplayName(preset.Provider);
            const auto previewCmd = preset.PreviewCommand();
            const auto risk = preset.Risk();
            const auto riskHint = risk == JumpAgentRisk::Danger ? RS_(L"QuickJumpAgentRiskDanger") :
                                  risk == JumpAgentRisk::Auto ? RS_(L"QuickJumpAgentRiskAuto") :
                                  RS_(L"QuickJumpAgentRiskSafe");
            const auto dirSummary = preset.WorkingDirectory.empty() ?
                                        RS_(L"QuickJumpAgentDirCurrent") :
                                        hstring{ preset.WorkingDirectory };
            const hstring subtitle = dirSummary + L" · " + hstring{ previewCmd };
            std::wstring keywords = L"agent preset launch 启动 预设 免审批 全自动 yolo ";
            keywords.append(preset.Provider);
            keywords.push_back(L' ');
            keywords.append(providerName);
            if (preset.Provider == L"agy")
            {
                keywords.append(L" antigravity");
            }
            else if (preset.Provider == L"dsh")
            {
                keywords.append(L" deepseek dsh-tui");
            }
            keywords.push_back(L' ');
            keywords.append(preset.Name);
            keywords.push_back(L' ');
            keywords.append(previewCmd);
            if (!preset.WorkingDirectory.empty())
            {
                keywords.push_back(L' ');
                keywords.append(preset.WorkingDirectory);
            }

            items.push_back({
                .Scope = JumpScope::Actions,
                .Name = hstring{ preset.Name },
                .Subtitle = subtitle,
                .Icon = L"\xE945",
                .Keywords = hstring{ keywords },
                .Hint = riskHint,
                .Invoke = [weak, presetId](auto intent, auto) {
                    if (const auto page = weak.get())
                    {
                        page->_QuickJumpAgentPreset(presetId, intent);
                    }
                },
                .Preview = [buildPresetPreview, preset, providerName](auto) {
                    return buildPresetPreview(preset, providerName, {});
                },
                .PreviewInDirectory = [buildPresetPreview, preset, providerName](const hstring& dirPath) {
                    return buildPresetPreview(preset, providerName, dirPath);
                },
                .AgentPreset = true,
                .Provider = provider,
                .Identity = presetId,
            });
        }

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
                const auto [rememberedId, rememberedName] = lookupRememberedAgent(previousDir->Path);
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
                    .Preview = [makeDirectoryPreview, parsedPrev, prevPath, rememberedName](auto) {
                        auto preview = makeDirectoryPreview(parsedPrev, prevPath);
                        const auto agentTip = !rememberedName.empty() ?
                                                  hstring{ RS_fmt(L"QuickJumpDirRememberedAgentTip", rememberedName) } :
                                                  RS_(L"QuickJumpDirTabAgentTip");
                        preview.Details = preview.Details + L"\n" + agentTip;
                        return preview;
                    },
                    .Directory = true,
                    .Favorite = false,
                    .PreviousDirectory = true,
                    .Identity = L"prev:" + prevPath,
                    .DirectoryPath = prevPath,
                    .RememberedPresetId = rememberedId,
                    .RememberedPresetName = rememberedName
                });
            }
        }

        std::vector<hstring> seen;
        const auto addDirectory = [&](const hstring& value, const bool favorite, const uint32_t visits = 0) {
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
            const hstring visitHint = !favorite && visits >= 2 ?
                                          hstring{ RS_fmt(L"QuickJumpVisitCount", visits) } :
                                          hstring{};
            const auto [rememberedId, rememberedName] = lookupRememberedAgent(directory->Path);
            items.push_back({
                .Scope = JumpScope::Directories,
                .Name = alias.empty() ? (name.empty() ? path : hstring{ name }) : alias,
                .Subtitle = path,
                .Icon = favorite ? L"\xE735" : L"\xE8B7",
                .Keywords = RS_(L"QuickJumpDirectories") + L" cd directory folder " + alias + L" " + path +
                            (rememberedName.empty() ? hstring{} : L" " + rememberedName),
                .Hint = favorite ? RS_(L"QuickJumpBookmark") : visitHint,
                .Invoke = [weak, path, alias](auto intent, auto) {
                    if (const auto page = weak.get())
                    {
                        page->_QuickJumpDirectory(path, intent, alias);
                    }
                },
                .Preview = [makeDirectoryPreview, parsedDir, path, favorite, visitHint, rememberedName](auto) {
                    auto preview = makeDirectoryPreview(parsedDir, path);
                    const auto agentTip = !rememberedName.empty() ?
                                              hstring{ RS_fmt(L"QuickJumpDirRememberedAgentTip", rememberedName) } :
                                              RS_(L"QuickJumpDirTabAgentTip");
                    std::wstring extra{ agentTip };
                    if (!visitHint.empty())
                    {
                        extra.append(L"\n");
                        extra.append(visitHint);
                    }
                    if (favorite)
                    {
                        extra.append(visitHint.empty() ? L"\n" : L"  ·  ");
                        extra.append(RS_(L"QuickJumpDirReorderTip"));
                    }
                    extra.append((visitHint.empty() && !favorite) ? L"\n" : L"  ·  ");
                    extra.append(RS_(L"QuickJumpOpenExplorerTip"));
                    preview.Details = preview.Details + L"\n" + hstring{ extra };
                    return preview;
                },
                .Directory = true,
                .Favorite = favorite,
                .Identity = path,
                .DirectoryPath = path,
                .RememberedPresetId = rememberedId,
                .RememberedPresetName = rememberedName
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
        {
            std::vector<std::wstring> recentList;
            recentList.reserve(recentRaw.size());
            for (const auto& r : recentRaw)
            {
                recentList.emplace_back(r);
            }
            for (const auto& frec : SortQuickJumpFrecency(recentList, currentEpochSec()))
            {
                addDirectory(hstring{ frec.Path }, false, frec.Visits);
            }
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
            if (_IsTitlebarGlobalTab(tab))
            {
                continue;
            }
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

        // Read bounded session title metadata across Codex, Claude, AGY, and DSH.
        const auto records = WorkspaceAgentResume::LoadAgentHistory(25, 80);

        co_await wil::resume_foreground(dispatcher);
        if (const auto page = weak.get(); page && generation == page->_quickJumpGeneration)
        {
            if (const auto palette = page->CommandPaletteElement(); palette && !records.empty())
            {
                std::vector<JumpEntry> entries;
                entries.reserve(records.size());
                const auto resumeTip = RS_(L"QuickJumpResume");
                for (const auto& rec : records)
                {
                    const hstring provider{ rec.Provider };
                    const hstring sessionId{ rec.SessionId };
                    const hstring workingDir{ rec.WorkingDirectory };
                    const hstring providerLabel{ WorkspaceAgentResume::ProviderDisplayName(rec.Provider) };

                    std::wstring subtitle{ providerLabel };
                    if (!rec.UpdatedAtText.empty())
                    {
                        subtitle.append(L" · ");
                        subtitle.append(rec.UpdatedAtText);
                    }
                    std::wstring leaf;
                    if (!rec.WorkingDirectory.empty())
                    {
                        leaf = std::filesystem::path{ rec.WorkingDirectory }.filename().wstring();
                        if (!leaf.empty())
                        {
                            subtitle.append(L" · ");
                            subtitle.append(leaf);
                        }
                    }

                    std::wstring keywords = L"历史 历程 歷程 会话 历史记录 history session ";
                    keywords.append(rec.Provider);
                    keywords.push_back(L' ');
                    keywords.append(providerLabel);
                    if (rec.Provider == WorkspaceAgentResume::AgyProvider)
                    {
                        keywords.append(L" antigravity");
                    }
                    else if (rec.Provider == WorkspaceAgentResume::DshProvider)
                    {
                        keywords.append(L" deepseek dsh-tui");
                    }
                    keywords.push_back(L' ');
                    keywords.append(rec.Title);
                    if (!rec.WorkingDirectory.empty())
                    {
                        keywords.push_back(L' ');
                        keywords.append(rec.WorkingDirectory);
                    }

                    entries.push_back({
                        .Scope = JumpScope::History,
                        .Name = hstring{ rec.Title },
                        .Subtitle = hstring{ subtitle },
                        .Icon = L"\xE81C",
                        .Keywords = hstring{ keywords },
                        .Hint = providerLabel,
                        .Invoke = [weak, provider, sessionId, workingDir](auto, auto) {
                            if (const auto p = weak.get())
                            {
                                if (const auto item = p->_WorkspaceItemForTab(p->_GetFocusedTab()))
                                {
                                    AgentResumeInfo info{};
                                    info.Version = WorkspaceAgentResume::CurrentVersion;
                                    info.WorkspaceId = item.WorkspaceId();
                                    info.Provider = provider;
                                    info.SessionId = sessionId;
                                    info.WorkingDirectory = !workingDir.empty() && Utils::IsValidDirectory(workingDir.c_str()) ?
                                                                workingDir :
                                                                item.WorkingDirectory();
                                    info.RequiresConfirmation = true;
                                    p->_ResumeWorkspaceAgent(std::move(info));
                                }
                            }
                        },
                        .Preview = [providerLabel, sessionId, workingDir, updated = hstring{ rec.UpdatedAtText }, resumeTip](auto) {
                            std::wstring details{ resumeTip };
                            if (!workingDir.empty())
                            {
                                details.append(L"\n\n");
                                details.append(workingDir);
                            }
                            details.append(L"\n");
                            details.append(sessionId);
                            if (!updated.empty())
                            {
                                details.append(L"\n");
                                details.append(updated);
                            }
                            return JumpPreview{ providerLabel, hstring{ details }, {} };
                        },
                        .Provider = provider,
                    });
                }
                winrt::get_self<implementation::CommandPalette>(palette)->AppendQuickJumpHistory(std::move(entries));
            }
        }
    }
}
