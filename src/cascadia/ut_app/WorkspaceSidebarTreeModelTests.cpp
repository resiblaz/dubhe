// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "precomp.h"

#include "../TerminalApp/WorkspaceSidebarTreeModel.h"
#include "../TerminalApp/WorkspaceUsageInspector.h"
#include "../TerminalApp/QuickJump.h"

#include <chrono>
#include <ctime>
#include <fstream>
#include <wil/resource.h>

using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace WEX::Common;
using namespace winrt::TerminalApp::implementation;

namespace TerminalAppUnitTests
{
    class WorkspaceSidebarTreeModelTests
    {
        BEGIN_TEST_CLASS(WorkspaceSidebarTreeModelTests)
        END_TEST_CLASS()

        TEST_METHOD(ProjectsThreeLevelTreeWhenSurfaceHasMultiplePanes);
        TEST_METHOD(AutoAccordionExpandsOnlySelectedWorkspace);
        TEST_METHOD(CollapseAndExpandAllPreserveManualStateAcrossSearch);
        TEST_METHOD(StatusFiltersAndCountsMatchAttentionAndRunning);
        TEST_METHOD(DetectsTerminalClaudeCodexAndAgyIcons);
        TEST_METHOD(ExplicitIdleIconOverridesStaleAgentTitle);
        TEST_METHOD(PruneCollapsedRemovesClosedWorkspaces);
        TEST_METHOD(RollsUpAgentPhasesAndCountsByPriority);
        TEST_METHOD(ProjectsFlatWorkspaceCardsWithAgentAndStatusCounts);
        TEST_METHOD(InspectsLocalClaudeCodexAndAgyUsageBucketsAndCosts);
        TEST_METHOD(InspectsVibeBarAccuracySqliteProtobufAndIncrementalCache);
        TEST_METHOD(InspectsDeepSeekHarnessProjCacheAndIncrementalCache);
        TEST_METHOD(QuickJumpQueries);
        TEST_METHOD(QuickJumpDirectories);
        TEST_METHOD(QuickJumpShellDetectionAndCdCommands);
        TEST_METHOD(QuickJumpTerminalStateClassification);
        TEST_METHOD(QuickJumpDirectoryHotkeysAndPreviousDir);
        TEST_METHOD(QuickJumpFrecencyAndBookmarkReorder);
        TEST_METHOD(QuickJumpAgentPresetsModelAndCommands);
        TEST_METHOD(QuickJumpDirectoryAgentMemoryAndComboCommands);

    private:
        static winrt::guid _makeGuid(uint32_t seed)
        {
            winrt::guid id{};
            id.Data1 = seed;
            id.Data2 = 0x1234;
            id.Data3 = 0x4567;
            id.Data4[0] = 0x89;
            return id;
        }
    };

    void WorkspaceSidebarTreeModelTests::QuickJumpQueries()
    {
        const auto parse = [](auto text) { return JumpQuery::Parse(text, JumpScope::All, L"24h"); };
        const auto query = parse(L"? Codex  7天");
        VERIFY_IS_TRUE(query.Scope == JumpScope::Usage);
        VERIFY_IS_TRUE(query.Range == L"7d");
        VERIFY_IS_TRUE(query.Text == L"Codex");
        VERIFY_IS_TRUE(parse(L"Claude 30D").Range == L"30d");
        VERIFY_IS_TRUE(parse(L"@app").Scope == JumpScope::Workspaces);
        VERIFY_IS_TRUE(parse(L"#5173").Scope == JumpScope::Terminals);
        VERIFY_IS_TRUE(parse(L">split").Scope == JumpScope::Actions);
        VERIFY_IS_TRUE(parse(L"~review").Scope == JumpScope::History);
        VERIFY_IS_TRUE(parse(L"/7d").Scope == JumpScope::Directories);
        VERIFY_IS_TRUE(parse(L"D:\\Projects\\7d").Scope == JumpScope::All);
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpDirectories()
    {
        const auto folder = JumpDirectory::Parse(L" app | D:/Team files/O'Brien [dev]/ ");
        VERIFY_IS_TRUE(folder.has_value());
        VERIFY_IS_TRUE(folder->Alias == L"app");
        VERIFY_IS_TRUE(folder->Path == L"D:\\Team files\\O'Brien [dev]");
        VERIFY_IS_TRUE(folder->PowerShellCommand() == L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath 'D:\\Team files\\O''Brien [dev]'\r");
        VERIFY_IS_TRUE(JumpDirectory::Parse(L"D:\\")->Path == L"D:\\");
        VERIFY_IS_FALSE(JumpDirectory::Parse(L"..\\app").has_value());
        VERIFY_IS_FALSE(JumpDirectory::Parse(L"\\\\server\\share").has_value());
        VERIFY_IS_FALSE(JumpDirectory::Parse(L"D:\\app\r\nfoo").has_value());
        VERIFY_IS_FALSE(JumpDirectory::Parse(L"alias|D:\\app|bad").has_value());
        VERIFY_IS_TRUE(JumpDirectory::Parse(L"D:\\it\u2019s")->PowerShellCommand().empty());
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpShellDetectionAndCdCommands()
    {
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"pwsh.exe") == JumpShellKind::PowerShell);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"C:\\Program Files\\PowerShell\\7\\PWSH.EXE") == JumpShellKind::PowerShell);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"powershell.exe") == JumpShellKind::PowerShell);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"C:\\Windows\\System32\\cmd.exe") == JumpShellKind::Cmd);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"C:\\Program Files\\Git\\bin\\bash.exe") == JumpShellKind::Bash);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"git-bash.exe") == JumpShellKind::Bash);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"wsl.exe") == JumpShellKind::Wsl);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"ubuntu.exe") == JumpShellKind::Wsl);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"agy.exe") == JumpShellKind::Unknown);
        VERIFY_IS_TRUE(JumpDirectory::DetectShellKind(L"") == JumpShellKind::Unknown);

        VERIFY_ARE_EQUAL(std::wstring{ L"pwsh" }, JumpDirectory::NormalizeShellName(L"C:\\Program Files\\PowerShell\\7\\PWSH.EXE", JumpShellKind::PowerShell));
        VERIFY_ARE_EQUAL(std::wstring{ L"cmd" }, JumpDirectory::NormalizeShellName(L"", JumpShellKind::Cmd));

        const auto folder = JumpDirectory::Parse(L" app | D:/Team files/O'Brien [dev]/ ");
        VERIFY_IS_TRUE(folder.has_value());
        VERIFY_ARE_EQUAL(
            std::wstring{ L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath 'D:\\Team files\\O''Brien [dev]'\r" },
            folder->CdCommandForShell(JumpShellKind::PowerShell, false));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"Set-Location -LiteralPath 'D:\\Team files\\O''Brien [dev]'" },
            folder->CdCommandForShell(JumpShellKind::PowerShell, true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd /d \"D:\\Team files\\O'Brien [dev]\"\r" },
            folder->CdCommandForShell(JumpShellKind::Cmd, false));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd /d \"D:\\Team files\\O'Brien [dev]\"" },
            folder->CdCommandForShell(JumpShellKind::Cmd, true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd '/d/Team files/O'\\''Brien [dev]'\r" },
            folder->CdCommandForShell(JumpShellKind::Bash, false));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd '/d/Team files/O'\\''Brien [dev]'" },
            folder->CdCommandForShell(JumpShellKind::Bash, true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd \"$(wslpath -u 'D:\\Team files\\O'\\''Brien [dev]')\"\r" },
            folder->CdCommandForShell(JumpShellKind::Wsl, false));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd \"$(wslpath -u 'D:\\Team files\\O'\\''Brien [dev]')\"" },
            folder->CdCommandForShell(JumpShellKind::Wsl, true));
        VERIFY_IS_TRUE(folder->CdCommandForShell(JumpShellKind::Unknown, false).empty());

        const auto driveRoot = JumpDirectory::Parse(L"F:\\");
        VERIFY_IS_TRUE(driveRoot.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"cd '/f/'\r" }, driveRoot->CdCommandForShell(JumpShellKind::Bash, false));
        VERIFY_ARE_EQUAL(std::wstring{ L"cd /d \"F:\\\"\r" }, driveRoot->CdCommandForShell(JumpShellKind::Cmd, false));

        // Security checks: cmd rejects env/delayed expansion metacharacters; PowerShell rejects typographic quotes.
        const auto percentDir = JumpDirectory::Parse(L"D:\\a\\%TEMP%");
        VERIFY_IS_TRUE(percentDir.has_value());
        VERIFY_IS_TRUE(percentDir->CdCommandForShell(JumpShellKind::Cmd, false).empty());
        VERIFY_IS_FALSE(percentDir->CdCommandForShell(JumpShellKind::PowerShell, false).empty());

        const auto bangDir = JumpDirectory::Parse(L"D:\\a\\!VAR!");
        VERIFY_IS_TRUE(bangDir.has_value());
        VERIFY_IS_TRUE(bangDir->CdCommandForShell(JumpShellKind::Cmd, false).empty());

        const auto lineSepDir = JumpDirectory::Parse(L"D:\\a\\b\u2028c");
        VERIFY_IS_TRUE(lineSepDir.has_value());
        VERIFY_IS_TRUE(lineSepDir->CdCommandForShell(JumpShellKind::PowerShell, false).empty());
        VERIFY_IS_TRUE(lineSepDir->CdCommandForShell(JumpShellKind::Cmd, false).empty());
        VERIFY_IS_TRUE(lineSepDir->CdCommandForShell(JumpShellKind::Bash, false).empty());
        VERIFY_IS_TRUE(lineSepDir->CdCommandForShell(JumpShellKind::Wsl, false).empty());
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpTerminalStateClassification()
    {
        auto makeIdleLocal = [](const JumpShellKind shell, std::wstring name) {
            JumpTerminalInspectionInput input{};
            input.HasControl = true;
            input.Connected = true;
            input.CanSplitPane = true;
            input.ProcessTreeQueried = true;
            input.HasActiveChild = false;
            input.Shell = shell;
            input.ShellName = std::move(name);
            return input;
        };

        // Idle pwsh with Oh-My-Posh rprompt / no OSC 133: IsAtEmptyShellPrompt is false, still Ready!
        {
            const auto ctx = ClassifyTerminalForQuickJump(makeIdleLocal(JumpShellKind::PowerShell, L"pwsh"));
            VERIFY_IS_TRUE(ctx.State == JumpInPlaceState::Ready);
            VERIFY_IS_TRUE(ctx.CanCdInPlace());
            VERIFY_IS_FALSE(ctx.CanClearAndCd());
            VERIFY_IS_TRUE(ctx.CanSplitPane);
        }

        // Idle cmd and Git Bash without OSC 133 are Ready.
        {
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(makeIdleLocal(JumpShellKind::Cmd, L"cmd")).CanCdInPlace());
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(makeIdleLocal(JumpShellKind::Bash, L"bash")).CanCdInPlace());
        }

        // Prompt with pending draft text becomes HasDraft with Clear & cd enabled.
        {
            auto input = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            input.CurrentCommandline = L"  git com  ";
            const auto ctx = ClassifyTerminalForQuickJump(input);
            VERIFY_IS_TRUE(ctx.State == JumpInPlaceState::HasDraft);
            VERIFY_ARE_EQUAL(std::wstring{ L"git com" }, ctx.DraftText);
            VERIFY_IS_FALSE(ctx.CanCdInPlace());
            VERIFY_IS_TRUE(ctx.CanClearAndCd());
        }

        // Active child process (e.g. agy or nested wsl with OSC 133) ALWAYS stays Busy.
        {
            auto input = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            input.HasActiveChild = true;
            input.ActiveProcessName = L"agy";
            input.IsAtEmptyShellPrompt = true;
            const auto ctx = ClassifyTerminalForQuickJump(input);
            VERIFY_IS_TRUE(ctx.State == JumpInPlaceState::Busy);
            VERIFY_ARE_EQUAL(std::wstring{ L"agy" }, ctx.ActiveProcessName);
            VERIFY_IS_FALSE(ctx.CanCdInPlace());
            VERIFY_IS_FALSE(ctx.CanClearAndCd());
        }

        // WSL requires OSC 133 empty-prompt confirmation (Toolhelp cannot see Linux children).
        {
            auto wslNoOsc = makeIdleLocal(JumpShellKind::Wsl, L"wsl");
            wslNoOsc.IsAtEmptyShellPrompt = false;
            const auto ctxNoOsc = ClassifyTerminalForQuickJump(wslNoOsc);
            VERIFY_IS_TRUE(ctxNoOsc.State == JumpInPlaceState::Unsupported);
            VERIFY_IS_FALSE(ctxNoOsc.CanCdInPlace());
            VERIFY_IS_FALSE(ctxNoOsc.CanClearAndCd());

            auto wslOsc = wslNoOsc;
            wslOsc.IsAtEmptyShellPrompt = true;
            const auto ctxOsc = ClassifyTerminalForQuickJump(wslOsc);
            VERIFY_IS_TRUE(ctxOsc.State == JumpInPlaceState::Ready);
            VERIFY_IS_TRUE(ctxOsc.CanCdInPlace());
        }

        // Safety guards: ReadOnly, HasSelection, Broadcast, Disconnected, GlobalTab, Unknown shell, Failed query.
        {
            auto ro = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            ro.ReadOnly = true;
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(ro).State == JumpInPlaceState::Unsupported);

            auto sel = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            sel.HasSelection = true;
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(sel).State == JumpInPlaceState::Unsupported);

            auto bcast = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            bcast.InputBroadcastActive = true;
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(bcast).State == JumpInPlaceState::Unsupported);

            auto disconnected = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            disconnected.Connected = false;
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(disconnected).State == JumpInPlaceState::Unsupported);

            auto globalTab = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            globalTab.IsGlobalTab = true;
            const auto globalCtx = ClassifyTerminalForQuickJump(globalTab);
            VERIFY_IS_TRUE(globalCtx.State == JumpInPlaceState::Unsupported);
            VERIFY_IS_FALSE(globalCtx.CanSplitPane);

            auto unknown = makeIdleLocal(JumpShellKind::Unknown, L"ssh");
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(unknown).State == JumpInPlaceState::Unsupported);

            auto failedQuery = makeIdleLocal(JumpShellKind::PowerShell, L"pwsh");
            failedQuery.ProcessTreeQueried = false;
            VERIFY_IS_TRUE(ClassifyTerminalForQuickJump(failedQuery).State == JumpInPlaceState::Unsupported);
        }
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpDirectoryHotkeysAndPreviousDir()
    {
        VERIFY_ARE_EQUAL(std::wstring{ L"1" }, FormatQuickJumpDirectoryHotkey(1, false));
        VERIFY_ARE_EQUAL(std::wstring{ L"9" }, FormatQuickJumpDirectoryHotkey(9, false));
        VERIFY_ARE_EQUAL(std::wstring{ L"Alt+1" }, FormatQuickJumpDirectoryHotkey(1, true));
        VERIFY_ARE_EQUAL(std::wstring{ L"Alt+9" }, FormatQuickJumpDirectoryHotkey(9, true));
        VERIFY_IS_TRUE(FormatQuickJumpDirectoryHotkey(0, false).empty());
        VERIFY_IS_TRUE(FormatQuickJumpDirectoryHotkey(10, false).empty());
        VERIFY_IS_TRUE(FormatQuickJumpDirectoryHotkey(10, true).empty());

        const std::vector<std::wstring> recents{
            L"f:/para/01_projects/dubhe/",
            L"bad-relative",
            L"F:\\PARA\\02_Areas\\RicherLife\\quant",
            L"D:\\Users\\Desktop\\TODO"
        };
        const auto prev = FindPreviousJumpDirectory(L"F:\\PARA\\01_Projects\\dubhe", recents);
        VERIFY_IS_TRUE(prev.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\02_Areas\\RicherLife\\quant" }, prev->Path);

        const auto prevWhenEmptyCwd = FindPreviousJumpDirectory(L"", recents);
        VERIFY_IS_TRUE(prevWhenEmptyCwd.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"f:\\para\\01_projects\\dubhe" }, prevWhenEmptyCwd->Path);

        const std::vector<std::wstring> onlySame{ L"F:\\PARA\\01_Projects\\dubhe" };
        VERIFY_IS_FALSE(FindPreviousJumpDirectory(L"f:\\para\\01_projects\\dubhe\\", onlySame).has_value());
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpFrecencyAndBookmarkReorder()
    {
        // Parse/Serialize round-trip + legacy plain-path compatibility
        const auto parsed = JumpDirectoryFrecency::Parse(L"frec|7|1798358400|F:\\PARA\\01_Projects\\dubhe");
        VERIFY_IS_TRUE(parsed.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\01_Projects\\dubhe" }, parsed->Path);
        VERIFY_ARE_EQUAL(7u, parsed->Visits);
        VERIFY_ARE_EQUAL(1798358400LL, parsed->LastEpochSec);
        VERIFY_ARE_EQUAL(std::wstring{ L"frec|7|1798358400|F:\\PARA\\01_Projects\\dubhe" }, parsed->Serialize());

        const auto legacy = JumpDirectoryFrecency::Parse(L"D:/Projects/app/");
        VERIFY_IS_TRUE(legacy.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"D:\\Projects\\app" }, legacy->Path);
        VERIFY_ARE_EQUAL(1u, legacy->Visits);
        VERIFY_ARE_EQUAL(0LL, legacy->LastEpochSec);
        VERIFY_IS_FALSE(JumpDirectoryFrecency::Parse(L"frec|bad|100|D:\\app").has_value());

        // RecordQuickJumpFrecency increments visits, debounces <3s repeats, preserves MRU front order
        std::vector<std::wstring> recent;
        const int64_t t0 = 1798350000LL;
        VERIFY_IS_TRUE(RecordQuickJumpFrecency(recent, L"F:\\PARA\\01_Projects\\dubhe", t0));
        VERIFY_IS_FALSE(RecordQuickJumpFrecency(recent, L"f:/para/01_projects/dubhe/", t0 + 2)); // debounced
        VERIFY_IS_TRUE(RecordQuickJumpFrecency(recent, L"F:\\PARA\\01_Projects\\dubhe", t0 + 10));
        VERIFY_IS_TRUE(RecordQuickJumpFrecency(recent, L"F:\\PARA\\01_Projects\\dubhe", t0 + 20));
        VERIFY_IS_TRUE(RecordQuickJumpFrecency(recent, L"F:\\PARA\\02_Areas\\quant", t0 + 30));
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), recent.size());

        // Storage stays chronological MRU so FindPreviousJumpDirectory returns the literal previous dir
        const auto prev = FindPreviousJumpDirectory(L"F:\\PARA\\02_Areas\\quant", recent);
        VERIFY_IS_TRUE(prev.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\01_Projects\\dubhe" }, prev->Path);

        // SortQuickJumpFrecency ranks frequent recent directory ahead of one-off visit
        const auto ranked = SortQuickJumpFrecency(recent, t0 + 40);
        VERIFY_ARE_EQUAL(static_cast<size_t>(2), ranked.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\01_Projects\\dubhe" }, ranked[0].Path);
        VERIFY_ARE_EQUAL(3u, ranked[0].Visits);
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\02_Areas\\quant" }, ranked[1].Path);
        VERIFY_ARE_EQUAL(1u, ranked[1].Visits);

        // ReorderJumpDirectoryBookmark swaps bookmarked entries cleanly with boundary guards
        std::vector<std::wstring> bookmarks{
            L"dubhe | F:\\PARA\\01_Projects\\dubhe",
            L"quant | F:\\PARA\\02_Areas\\quant",
            L"D:\\Users\\Desktop\\TODO"
        };
        VERIFY_IS_FALSE(ReorderJumpDirectoryBookmark(bookmarks, L"F:\\PARA\\01_Projects\\dubhe", -1));
        VERIFY_IS_FALSE(ReorderJumpDirectoryBookmark(bookmarks, L"D:\\Users\\Desktop\\TODO", 1));
        VERIFY_IS_TRUE(ReorderJumpDirectoryBookmark(bookmarks, L"f:\\para\\02_areas\\quant", -1));
        VERIFY_ARE_EQUAL(std::wstring{ L"quant | F:\\PARA\\02_Areas\\quant" }, bookmarks[0]);
        VERIFY_ARE_EQUAL(std::wstring{ L"dubhe | F:\\PARA\\01_Projects\\dubhe" }, bookmarks[1]);
        VERIFY_IS_TRUE(ReorderJumpDirectoryBookmark(bookmarks, L"F:\\PARA\\02_Areas\\quant", 1));
        VERIFY_ARE_EQUAL(std::wstring{ L"dubhe | F:\\PARA\\01_Projects\\dubhe" }, bookmarks[0]);
        VERIFY_ARE_EQUAL(std::wstring{ L"quant | F:\\PARA\\02_Areas\\quant" }, bookmarks[1]);
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpAgentPresetsModelAndCommands()
    {
        // Default presets exist and all round-trip cleanly through Serialize/Parse
        auto defaults = JumpAgentPreset::DefaultPresets();
        VERIFY_IS_TRUE(defaults.size() >= 6u);
        for (const auto& preset : defaults)
        {
            const auto serialized = preset.Serialize();
            const auto parsed = JumpAgentPreset::Parse(serialized);
            VERIFY_IS_TRUE(parsed.has_value());
            VERIFY_ARE_EQUAL(preset.Id, parsed->Id);
            VERIFY_ARE_EQUAL(preset.Name, parsed->Name);
            VERIFY_ARE_EQUAL(preset.Provider, parsed->Provider);
            VERIFY_ARE_EQUAL(preset.PermissionMode, parsed->PermissionMode);
            VERIFY_IS_TRUE(preset.Target == parsed->Target);
        }

        // Custom preset with fixed dir & extra flags round-trips and normalizes slashes
        const JumpAgentPreset custom{
            .Id = L"custom:quant",
            .Name = L"Claude Quant",
            .Provider = L"claude",
            .PermissionMode = L"acceptEdits",
            .Target = JumpAgentTarget::NewTab,
            .WorkingDirectory = L"F:/PARA/02_Areas/quant/",
            .ExtraArgs = L"--model   sonnet",
        };
        const auto parsedCustom = JumpAgentPreset::Parse(custom.Serialize());
        VERIFY_IS_TRUE(parsedCustom.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"F:\\PARA\\02_Areas\\quant" }, parsedCustom->WorkingDirectory);
        VERIFY_ARE_EQUAL(std::wstring{ L"--model sonnet" }, parsedCustom->ExtraArgs);
        VERIFY_IS_TRUE(parsedCustom->Risk() == JumpAgentRisk::Auto);
        VERIFY_ARE_EQUAL(std::wstring{ L"--permission-mode acceptEdits --model sonnet" }, parsedCustom->CliFlags());
        VERIFY_ARE_EQUAL(std::wstring{ L"claude --permission-mode acceptEdits --model sonnet\r" }, parsedCustom->InPlaceCommandForShell(JumpShellKind::PowerShell));
        VERIFY_IS_TRUE(parsedCustom->InPlaceCommandForShell(JumpShellKind::Wsl).empty());
        VERIFY_IS_TRUE(parsedCustom->InPlaceCommandForShell(JumpShellKind::Unknown).empty());

        // Risk classification & DSH shell-specific env syntax
        const JumpAgentPreset dshDanger{
            .Id = L"custom:dsh",
            .Name = L"DSH Full",
            .Provider = L"dsh",
            .PermissionMode = L"danger",
            .Target = JumpAgentTarget::Smart,
        };
        VERIFY_IS_TRUE(dshDanger.Risk() == JumpAgentRisk::Danger);
        VERIFY_ARE_EQUAL(std::wstring{ L"danger-full-access" }, dshDanger.DshPermissionEnvValue());
        VERIFY_ARE_EQUAL(std::wstring{ L"$env:DSH_PERMISSION_MODE='danger-full-access'; dsh-tui\r" }, dshDanger.InPlaceCommandForShell(JumpShellKind::PowerShell));
        VERIFY_ARE_EQUAL(std::wstring{ L"set \"DSH_PERMISSION_MODE=danger-full-access\" & dsh-tui\r" }, dshDanger.InPlaceCommandForShell(JumpShellKind::Cmd));
        VERIFY_ARE_EQUAL(std::wstring{ L"DSH_PERMISSION_MODE='danger-full-access' dsh-tui\r" }, dshDanger.InPlaceCommandForShell(JumpShellKind::Bash));

        const JumpAgentPreset agySafe{
            .Id = L"custom:agy-safe",
            .Name = L"AGY Safe",
            .Provider = L"agy",
            .PermissionMode = L"default",
            .Target = JumpAgentTarget::SplitPane,
        };
        VERIFY_IS_TRUE(agySafe.Risk() == JumpAgentRisk::Safe);
        VERIFY_IS_TRUE(agySafe.CliFlags().empty());
        VERIFY_ARE_EQUAL(std::wstring{ L"agy" }, agySafe.PreviewCommand());

        // Security guards: reject injection metacharacters in ExtraArgs and malformed records
        VERIFY_IS_TRUE(JumpAgentPreset::IsSafeExtraArgs(L"--model opus-4.6 --verbose"));
        VERIFY_IS_FALSE(JumpAgentPreset::IsSafeExtraArgs(L"--model foo; whoami"));
        VERIFY_IS_FALSE(JumpAgentPreset::IsSafeExtraArgs(L"--model \"foo\""));
        VERIFY_IS_FALSE(JumpAgentPreset::IsSafeExtraArgs(L"--model $(calc)"));
        VERIFY_IS_FALSE(JumpAgentPreset::IsSafeExtraArgs(L"--model %TEMP%"));
        VERIFY_IS_FALSE(JumpAgentPreset::Parse(L"preset|id|agy|skip|smart|Name||--foo;bar").has_value());
        VERIFY_IS_FALSE(JumpAgentPreset::Parse(L"preset|id|unknown|skip|smart|Name||").has_value());
        VERIFY_IS_FALSE(JumpAgentPreset::Parse(L"preset|id|agy|skip|smart|Name|relative\\dir|").has_value());

        // ReorderPresets swaps cleanly and guards boundaries
        VERIFY_IS_FALSE(JumpAgentPreset::ReorderPresets(defaults, defaults.front().Id, -1));
        VERIFY_IS_FALSE(JumpAgentPreset::ReorderPresets(defaults, defaults.back().Id, 1));
        const auto secondId = defaults[1].Id;
        const auto firstId = defaults[0].Id;
        VERIFY_IS_TRUE(JumpAgentPreset::ReorderPresets(defaults, secondId, -1));
        VERIFY_ARE_EQUAL(secondId, defaults[0].Id);
        VERIFY_ARE_EQUAL(firstId, defaults[1].Id);
        VERIFY_IS_TRUE(JumpAgentPreset::ReorderPresets(defaults, secondId, 1));
        VERIFY_ARE_EQUAL(firstId, defaults[0].Id);
        VERIFY_ARE_EQUAL(secondId, defaults[1].Id);
    }

    void WorkspaceSidebarTreeModelTests::QuickJumpDirectoryAgentMemoryAndComboCommands()
    {
        // 1. Directory-Agent binding parse/serialize + validation
        const auto binding = JumpDirectoryAgentBinding::Parse(L"diragent|builtin:agy-skip|f:/para/01_projects/dubhe/");
        VERIFY_IS_TRUE(binding.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"builtin:agy-skip" }, binding->PresetId);
        VERIFY_ARE_EQUAL(std::wstring{ L"f:\\para\\01_projects\\dubhe" }, binding->DirectoryPath);
        VERIFY_ARE_EQUAL(std::wstring{ L"diragent|builtin:agy-skip|f:\\para\\01_projects\\dubhe" }, binding->Serialize());
        VERIFY_IS_FALSE(JumpDirectoryAgentBinding::Parse(L"diragent||D:\\app").has_value());
        VERIFY_IS_FALSE(JumpDirectoryAgentBinding::Parse(L"diragent|id|relative\\dir").has_value());

        // 2. Recording directory memory before customizing presets preserves built-in defaults
        std::vector<std::wstring> rawState;
        VERIFY_IS_TRUE(RecordDirectoryAgentMemory(rawState, L"F:/PARA/01_Projects/dubhe/", L"builtin:agy-skip"));
        VERIFY_IS_TRUE(RecordDirectoryAgentMemory(rawState, L"F:\\PARA\\02_Areas\\quant", L"builtin:claude-skip"));
        const auto stillDefaults = ParseStoredAgentPresets(rawState, true);
        VERIFY_IS_TRUE(stillDefaults.size() >= 6u);

        const auto foundDubhe = FindRememberedAgentForDirectory(rawState, L"f:\\para\\01_projects\\dubhe\\");
        VERIFY_IS_TRUE(foundDubhe.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"builtin:agy-skip" }, *foundDubhe);

        // Updating memory for same directory replaces without duplicates and honors cap
        VERIFY_IS_TRUE(RecordDirectoryAgentMemory(rawState, L"F:\\PARA\\01_Projects\\dubhe", L"builtin:codex-full-auto", 2));
        const auto updatedDubhe = FindRememberedAgentForDirectory(rawState, L"F:\\PARA\\01_Projects\\dubhe");
        VERIFY_IS_TRUE(updatedDubhe.has_value());
        VERIFY_ARE_EQUAL(std::wstring{ L"builtin:codex-full-auto" }, *updatedDubhe);
        VERIFY_IS_TRUE(RecordDirectoryAgentMemory(rawState, L"D:\\Work\\third", L"builtin:dsh-auto", 2));
        VERIFY_IS_FALSE(FindRememberedAgentForDirectory(rawState, L"F:\\PARA\\02_Areas\\quant").has_value());

        // 3. Saving custom (or empty) presets preserves existing diragent memory records
        const auto emptyCustomState = BuildStoredAgentPresetsState({}, rawState);
        VERIFY_IS_TRUE(ParseStoredAgentPresets(emptyCustomState, true).empty());
        VERIFY_IS_TRUE(FindRememberedAgentForDirectory(emptyCustomState, L"F:\\PARA\\01_Projects\\dubhe").has_value());
        VERIFY_IS_TRUE(FindRememberedAgentForDirectory(emptyCustomState, L"D:\\Work\\third").has_value());

        // 4. OrderPresetsForDirectory promotes remembered preset to index 0 (hotkey 1)
        const auto ordered = OrderPresetsForDirectory(JumpAgentPreset::DefaultPresets(), L"builtin:dsh-auto");
        VERIFY_ARE_EQUAL(std::wstring{ L"builtin:dsh-auto" }, ordered[0].Id);
        VERIFY_ARE_EQUAL(std::wstring{ L"builtin:agy-skip" }, ordered[1].Id);

        // 5. One-step combo in-place commands (cd + agent) across PowerShell / CMD / Bash
        const JumpAgentPreset agySkip{
            .Id = L"builtin:agy-skip",
            .Name = L"AGY · 免审批",
            .Provider = L"agy",
            .PermissionMode = L"skip",
            .Target = JumpAgentTarget::Smart,
        };
        VERIFY_ARE_EQUAL(
            std::wstring{ L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath 'F:\\PARA\\01_Projects\\dubhe'; if ($?) { agy --dangerously-skip-permissions }\r" },
            agySkip.InPlaceCommandForShellInDirectory(JumpShellKind::PowerShell, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd /d \"F:\\PARA\\01_Projects\\dubhe\" && agy --dangerously-skip-permissions\r" },
            agySkip.InPlaceCommandForShellInDirectory(JumpShellKind::Cmd, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd '/f/PARA/01_Projects/dubhe' && agy --dangerously-skip-permissions\r" },
            agySkip.InPlaceCommandForShellInDirectory(JumpShellKind::Bash, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"Set-Location -LiteralPath 'F:\\PARA\\01_Projects\\dubhe'; agy --dangerously-skip-permissions" },
            agySkip.PreviewCommandInDirectory(JumpShellKind::PowerShell, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_IS_TRUE(agySkip.InPlaceCommandForShellInDirectory(JumpShellKind::Wsl, L"F:\\PARA\\01_Projects\\dubhe", true).empty());
        VERIFY_IS_TRUE(agySkip.InPlaceCommandForShellInDirectory(JumpShellKind::Cmd, L"D:\\a\\%TEMP%", true).empty());

        // DSH combo commands properly parenthesize set & invoke in CMD and export env in PS/Bash
        const JumpAgentPreset dshAuto{
            .Id = L"builtin:dsh-auto",
            .Name = L"DSH · 自动模式",
            .Provider = L"dsh",
            .PermissionMode = L"auto",
            .Target = JumpAgentTarget::Smart,
        };
        VERIFY_ARE_EQUAL(
            std::wstring{ L"Microsoft.PowerShell.Management\\Set-Location -LiteralPath 'F:\\PARA\\01_Projects\\dubhe'; if ($?) { $env:DSH_PERMISSION_MODE='auto'; dsh-tui }\r" },
            dshAuto.InPlaceCommandForShellInDirectory(JumpShellKind::PowerShell, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd /d \"F:\\PARA\\01_Projects\\dubhe\" && (set \"DSH_PERMISSION_MODE=auto\" & dsh-tui)\r" },
            dshAuto.InPlaceCommandForShellInDirectory(JumpShellKind::Cmd, L"F:\\PARA\\01_Projects\\dubhe", true));
        VERIFY_ARE_EQUAL(
            std::wstring{ L"cd '/f/PARA/01_Projects/dubhe' && DSH_PERMISSION_MODE='auto' dsh-tui\r" },
            dshAuto.InPlaceCommandForShellInDirectory(JumpShellKind::Bash, L"F:\\PARA\\01_Projects\\dubhe", true));
    }

    void WorkspaceSidebarTreeModelTests::ProjectsThreeLevelTreeWhenSurfaceHasMultiplePanes()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs;

        SidebarWorkspaceInput ws{};
        ws.WorkspaceId = _makeGuid(1);
        ws.Title = L"Winmux Core";
        ws.Directory = L"F:\\codes\\win_terminal";
        ws.GitBranch = L"develop";
        ws.IsSelected = true;

        SidebarSurfaceInput sfMulti{};
        sfMulti.SurfaceId = _makeGuid(101);
        sfMulti.Title = L"codex · sidebar";
        sfMulti.IsActive = true;
        sfMulti.IsRunning = true;
        sfMulti.Panes.push_back(SidebarPaneInput{ 0, L"codex", true, false, true });
        sfMulti.Panes.push_back(SidebarPaneInput{ 1, L"pwsh build", false, true, false });
        ws.Surfaces.push_back(std::move(sfMulti));

        SidebarSurfaceInput sfSingle{};
        sfSingle.SurfaceId = _makeGuid(102);
        sfSingle.Title = L"git diff";
        sfSingle.Panes.push_back(SidebarPaneInput{ 0, L"pwsh", true, false, false });
        ws.Surfaces.push_back(std::move(sfSingle));

        model.SetSelectedWorkspace(ws.WorkspaceId);
        inputs.push_back(std::move(ws));

        const auto projection = model.Project(inputs);
        VERIFY_ARE_EQUAL(2u, projection.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(1u, projection.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(1u, projection.RunningSurfaceCount);
        VERIFY_IS_TRUE(projection.AnyWorkspaceExpanded);
        VERIFY_IS_FALSE(projection.IsFiltered);

        // Expect: Workspace, Surface1, Pane0, Pane1, Surface2 (single-pane surface emits no 3rd level)
        VERIFY_ARE_EQUAL(size_t{ 5 }, projection.Nodes.size());
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(projection.Nodes[0].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(projection.Nodes[1].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(projection.Nodes[1].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Pane), static_cast<int>(projection.Nodes[2].Kind));
        VERIFY_ARE_EQUAL(0u, projection.Nodes[2].PaneId);
        VERIFY_IS_FALSE(projection.Nodes[2].IsLastChild);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(projection.Nodes[2].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Pane), static_cast<int>(projection.Nodes[3].Kind));
        VERIFY_ARE_EQUAL(1u, projection.Nodes[3].PaneId);
        VERIFY_IS_TRUE(projection.Nodes[3].IsLastChild);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Attention), static_cast<int>(projection.Nodes[3].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(projection.Nodes[3].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(projection.Nodes[4].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(projection.Nodes[4].Icon));
    }

    void WorkspaceSidebarTreeModelTests::AutoAccordionExpandsOnlySelectedWorkspace()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        const auto ws1Id = _makeGuid(1);
        const auto ws2Id = _makeGuid(2);

        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = ws1Id;
        inputs[0].Title = L"Workspace 1";
        inputs[0].IsSelected = true;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{ _makeGuid(11), L"PowerShell", L"", 0, true });

        inputs[1].WorkspaceId = ws2Id;
        inputs[1].Title = L"Workspace 2";
        inputs[1].IsSelected = false;
        inputs[1].UnreadCount = 2;
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{ _makeGuid(21), L"claude", L"ready", 2, false, false, true });

        model.SetSelectedWorkspace(ws1Id);
        auto proj = model.Project(inputs);
        // ws1 expanded (+1 surface), ws2 collapsed (+collapsed unread badge) -> 3 nodes total.
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_IS_FALSE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[1].Kind));
        VERIFY_ARE_EQUAL(ws2Id, proj.Nodes[2].WorkspaceId);
        VERIFY_IS_TRUE(proj.Nodes[2].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[2].ShowCollapsedUnread);

        // Switching selection to ws2 auto-collapses ws1 and auto-expands ws2.
        inputs[0].IsSelected = false;
        inputs[1].IsSelected = true;
        model.SetSelectedWorkspace(ws2Id);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(ws1Id, proj.Nodes[0].WorkspaceId);
        VERIFY_IS_TRUE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(ws2Id, proj.Nodes[1].WorkspaceId);
        VERIFY_IS_FALSE(proj.Nodes[1].IsCollapsed);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[2].Kind));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(proj.Nodes[2].Icon));
    }

    void WorkspaceSidebarTreeModelTests::CollapseAndExpandAllPreserveManualStateAcrossSearch()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        const auto ws1Id = _makeGuid(1);
        const auto ws2Id = _makeGuid(2);

        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = ws1Id;
        inputs[0].Title = L"Backend API";
        inputs[0].IsSelected = false;
        inputs[0].UnreadCount = 2;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(11), L"claude · auth", L"awaiting approval", 2, false, false, true, false, SidebarIconKind::Terminal, { SidebarPaneInput{ 0, L"claude", true, true, false } }
        });

        inputs[1].WorkspaceId = ws2Id;
        inputs[1].Title = L"SSH Ops";
        inputs[1].IsSelected = true;
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(21), L"ssh prod-gateway", L"", 0, true, false, false, false, SidebarIconKind::Terminal, { SidebarPaneInput{ 0, L"ssh", true, false, false } }
        });

        model.SetSelectedWorkspace(ws2Id);

        // By default ws1 (unselected) is collapsed and ws2 (selected) is expanded.
        auto proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());
        VERIFY_IS_TRUE(proj.Nodes[0].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[0].ShowCollapsedUnread);
        VERIFY_IS_FALSE(proj.Nodes[1].IsCollapsed);

        // Search matching ws1's child surface temporarily expands ws1 without erasing accordion state.
        model.SetSearchQuery(L"AUTH");
        proj = model.Project(inputs);
        VERIFY_IS_TRUE(proj.IsFiltered);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_IS_FALSE(proj.Nodes[0].IsCollapsed);
        VERIFY_ARE_EQUAL(ws1Id, proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Surface), static_cast<int>(proj.Nodes[1].Kind));

        // Clearing search restores ws1 collapsed and ws2 expanded.
        model.SetSearchQuery(L"");
        proj = model.Project(inputs);
        VERIFY_IS_FALSE(proj.IsFiltered);
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(ws1Id));
        VERIFY_IS_FALSE(model.IsWorkspaceCollapsed(ws2Id));
        VERIFY_ARE_EQUAL(size_t{ 3 }, proj.Nodes.size());

        // ToggleCollapseAll collapses all since ws2 is expanded, then expands all on second call.
        VERIFY_IS_TRUE(model.ToggleCollapseAll({ ws1Id, ws2Id }));
        proj = model.Project(inputs);
        VERIFY_IS_FALSE(proj.AnyWorkspaceExpanded);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());

        VERIFY_IS_FALSE(model.ToggleCollapseAll({ ws1Id, ws2Id }));
        proj = model.Project(inputs);
        VERIFY_IS_TRUE(proj.AnyWorkspaceExpanded);
        VERIFY_ARE_EQUAL(size_t{ 4 }, proj.Nodes.size());
    }

    void WorkspaceSidebarTreeModelTests::StatusFiltersAndCountsMatchAttentionAndRunning()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs(2);
        inputs[0].WorkspaceId = _makeGuid(10);
        inputs[0].Title = L"Alpha";
        inputs[0].IsSelected = true;
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(101), L"dev server", L"", 0, false, true, false, false, SidebarIconKind::Terminal, {}
        });
        inputs[0].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(102), L"idle shell", L"", 0, false, false, false, false, SidebarIconKind::Terminal, {}
        });

        inputs[1].WorkspaceId = _makeGuid(20);
        inputs[1].Title = L"Beta";
        inputs[1].Surfaces.push_back(SidebarSurfaceInput{
            _makeGuid(201), L"agent task", L"done", 1, false, false, true, false, SidebarIconKind::Terminal, {}
        });

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        model.SetFilterMode(SidebarFilterMode::Running);
        auto proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(3u, proj.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.RunningSurfaceCount);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(_makeGuid(10), proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(_makeGuid(101), proj.Nodes[1].SurfaceId);

        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(_makeGuid(20), proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(_makeGuid(201), proj.Nodes[1].SurfaceId);
    }

    void WorkspaceSidebarTreeModelTests::DetectsTerminalClaudeCodexAndAgyIcons()
    {
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"PowerShell")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"strategy-notes")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"Claude Code")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Claude), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"claude.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"codex · refactor")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Codex), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"codex.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"agy")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"agy.exe")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Agy), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"Antigravity CLI")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Dsh), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"dsh")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Dsh), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"dsh-tui")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Dsh), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"dsht")));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Dsh), static_cast<int>(WorkspaceSidebarTreeModel::DetectIconKind(L"DeepSeek Harness")));
    }

    void WorkspaceSidebarTreeModelTests::ExplicitIdleIconOverridesStaleAgentTitle()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        SidebarWorkspaceInput ws{};
        ws.WorkspaceId = _makeGuid(50);
        ws.Title = L"Agent Workspace";
        ws.IsSelected = true;

        // When a live native shell exits claude back to prompt, UseExplicitIcon=true keeps Terminal
        // even if the terminal title still says "claude".
        SidebarSurfaceInput sf{};
        sf.SurfaceId = _makeGuid(501);
        sf.Title = L"claude";
        sf.Icon = SidebarIconKind::Terminal;
        sf.UseExplicitIcon = true;
        sf.Panes.push_back(SidebarPaneInput{ 0, L"claude", true, false, false, SidebarIconKind::Terminal, true });
        ws.Surfaces.push_back(std::move(sf));

        model.SetSelectedWorkspace(ws.WorkspaceId);
        const auto proj = model.Project({ ws });
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarIconKind::Terminal), static_cast<int>(proj.Nodes[1].Icon));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Idle), static_cast<int>(proj.Nodes[1].Status));
    }

    void WorkspaceSidebarTreeModelTests::PruneCollapsedRemovesClosedWorkspaces()
    {
        WorkspaceSidebarTreeModel model;
        const auto keepId = _makeGuid(1);
        const auto closedId = _makeGuid(2);
        model.SetSelectedWorkspace(keepId);
        model.SetWorkspaceCollapsed(keepId, true, true);
        model.SetWorkspaceCollapsed(closedId, false, false);

        model.PruneCollapsed({ keepId });
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(keepId, true));
        VERIFY_IS_TRUE(model.IsWorkspaceCollapsed(closedId, false));
    }

    void WorkspaceSidebarTreeModelTests::RollsUpAgentPhasesAndCountsByPriority()
    {
        WorkspaceSidebarTreeModel model;
        model.SetFlatWorkspaceMode(false);
        std::vector<SidebarWorkspaceInput> inputs(2);

        inputs[0].WorkspaceId = _makeGuid(80);
        inputs[0].Title = L"Agent Fleet";
        inputs[0].IsSelected = true;

        // Surface 0: two split panes — Thinking + WaitingApproval -> rolls up to WaitingApproval
        SidebarSurfaceInput sfApproval{};
        sfApproval.SurfaceId = _makeGuid(801);
        sfApproval.Title = L"claude · feature";
        SidebarPaneInput pThinking{ 0, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking, L"Running tests" };
        SidebarPaneInput pApproval{ 1, L"codex", true, true, false, SidebarIconKind::Codex, true, L"codex", AgentActivityPhase::WaitingApproval, L"Bash: git push" };
        sfApproval.Panes.push_back(std::move(pThinking));
        sfApproval.Panes.push_back(std::move(pApproval));
        inputs[0].Surfaces.push_back(std::move(sfApproval));

        // Surface 1: single pane Thinking
        SidebarSurfaceInput sfThinking{};
        sfThinking.SurfaceId = _makeGuid(802);
        sfThinking.Title = L"agy · refactor";
        sfThinking.Panes.push_back(SidebarPaneInput{ 0, L"agy", false, false, true, SidebarIconKind::Agy, true, L"agy", AgentActivityPhase::Thinking, L"Editing files" });
        inputs[0].Surfaces.push_back(std::move(sfThinking));

        // Workspace 1 (collapsed): Completed surface
        inputs[1].WorkspaceId = _makeGuid(90);
        inputs[1].Title = L"Completed Repo";
        inputs[1].IsSelected = false;
        SidebarSurfaceInput sfCompleted{};
        sfCompleted.SurfaceId = _makeGuid(901);
        sfCompleted.Title = L"claude · review";
        sfCompleted.Panes.push_back(SidebarPaneInput{ 0, L"claude", false, true, false, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Completed, L"Review finished" });
        inputs[1].Surfaces.push_back(std::move(sfCompleted));

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        auto proj = model.Project(inputs);

        VERIFY_ARE_EQUAL(3u, proj.TotalSurfaceCount);
        VERIFY_ARE_EQUAL(2u, proj.AttentionSurfaceCount);
        VERIFY_ARE_EQUAL(2u, proj.RunningSurfaceCount);
        VERIFY_ARE_EQUAL(1u, proj.WaitingApprovalCount);
        VERIFY_ARE_EQUAL(1u, proj.CompletedCount);
        VERIFY_ARE_EQUAL(2u, proj.ThinkingCount);

        // Workspace 0 rolls up to WaitingApproval; Workspace 1 (collapsed) rolls up to Completed.
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[0].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[1].Status));
        VERIFY_ARE_EQUAL(std::wstring{ L"Bash: git push" }, proj.Nodes[1].AgentDetail);
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Thinking), static_cast<int>(proj.Nodes[2].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::WaitingApproval), static_cast<int>(proj.Nodes[3].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Thinking), static_cast<int>(proj.Nodes[4].Status));
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarStatusKind::Completed), static_cast<int>(proj.Nodes[5].Status));
        VERIFY_IS_TRUE(proj.Nodes[5].IsCollapsed);
        VERIFY_IS_TRUE(proj.Nodes[5].ShowCollapsedUnread);

        // Attention filter includes WaitingApproval + Completed surfaces.
        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 6 }, proj.Nodes.size()); // ws0, sf0, pane0, pane1, ws1, sfCompleted

        // Running filter includes Thinking surfaces.
        model.SetFilterMode(SidebarFilterMode::Running);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 5 }, proj.Nodes.size()); // ws0, sf0, pane0, pane1, sf1
    }

    void WorkspaceSidebarTreeModelTests::ProjectsFlatWorkspaceCardsWithAgentAndStatusCounts()
    {
        WorkspaceSidebarTreeModel model;
        VERIFY_IS_TRUE(model.FlatWorkspaceMode());

        std::vector<SidebarWorkspaceInput> inputs(2);

        // Workspace 0: OrionJS — 2 terminals (both Claude: 1 WaitingApproval, 1 Thinking)
        inputs[0].WorkspaceId = _makeGuid(201);
        inputs[0].Title = L"OrionJS";
        inputs[0].IsSelected = true;
        SidebarSurfaceInput orionSf1{};
        orionSf1.SurfaceId = _makeGuid(211);
        orionSf1.Title = L"claude auth";
        orionSf1.Panes.push_back(SidebarPaneInput{ 0, L"claude", true, true, false, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::WaitingApproval, L"Apply patch?" });
        inputs[0].Surfaces.push_back(std::move(orionSf1));
        SidebarSurfaceInput orionSf2{};
        orionSf2.SurfaceId = _makeGuid(212);
        orionSf2.Title = L"claude tests";
        orionSf2.Panes.push_back(SidebarPaneInput{ 0, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking, L"Running pnpm test" });
        inputs[0].Surfaces.push_back(std::move(orionSf2));

        // Workspace 1: 7 terminals across surfaces + split panes (1 AGY, 1 Claude, 1 Codex, 4 Plain; 4 running)
        inputs[1].WorkspaceId = _makeGuid(202);
        inputs[1].Title = L"Scratch Workspace";
        SidebarSurfaceInput scratchAgy{};
        scratchAgy.SurfaceId = _makeGuid(221);
        scratchAgy.Title = L"agy";
        scratchAgy.Panes.push_back(SidebarPaneInput{ 0, L"agy", true, false, true, SidebarIconKind::Agy, true, L"agy", AgentActivityPhase::Thinking });
        scratchAgy.Panes.push_back(SidebarPaneInput{ 1, L"claude", false, false, true, SidebarIconKind::Claude, true, L"claude", AgentActivityPhase::Thinking });
        inputs[1].Surfaces.push_back(std::move(scratchAgy));

        SidebarSurfaceInput scratchCodex{};
        scratchCodex.SurfaceId = _makeGuid(222);
        scratchCodex.Title = L"codex";
        scratchCodex.Panes.push_back(SidebarPaneInput{ 0, L"codex", false, false, true, SidebarIconKind::Codex, true, L"codex", AgentActivityPhase::Thinking });
        inputs[1].Surfaces.push_back(std::move(scratchCodex));

        for (uint32_t i = 0; i < 4; ++i)
        {
            SidebarSurfaceInput sh{};
            sh.SurfaceId = _makeGuid(230 + i);
            sh.Title = L"pwsh";
            sh.Panes.push_back(SidebarPaneInput{ 0, L"pwsh", false, false, i == 0, SidebarIconKind::Terminal, true });
            inputs[1].Surfaces.push_back(std::move(sh));
        }

        model.SetSelectedWorkspace(inputs[0].WorkspaceId);
        auto proj = model.Project(inputs);

        // Flat mode emits ONLY Workspace rows (zero nested Surface or Pane rows).
        VERIFY_ARE_EQUAL(size_t{ 2 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionWorkspaceCount);
        VERIFY_ARE_EQUAL(2u, proj.RunningWorkspaceCount);

        const auto& ws0 = proj.Nodes[0];
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(ws0.Kind));
        VERIFY_ARE_EQUAL(1u, ws0.WorkspaceOrdinal);
        VERIFY_ARE_EQUAL(2u, ws0.TerminalCount);
        VERIFY_ARE_EQUAL(1u, ws0.NeedsYouCount);
        VERIFY_ARE_EQUAL(1u, ws0.RunningCount);
        VERIFY_ARE_EQUAL(0u, ws0.AgyCount);
        VERIFY_ARE_EQUAL(2u, ws0.ClaudeCount);
        VERIFY_ARE_EQUAL(0u, ws0.CodexCount);
        VERIFY_ARE_EQUAL(0u, ws0.PlainTerminalCount);

        const auto& ws1 = proj.Nodes[1];
        VERIFY_ARE_EQUAL(static_cast<int>(SidebarNodeKind::Workspace), static_cast<int>(ws1.Kind));
        VERIFY_ARE_EQUAL(2u, ws1.WorkspaceOrdinal);
        VERIFY_ARE_EQUAL(7u, ws1.TerminalCount);
        VERIFY_ARE_EQUAL(0u, ws1.NeedsYouCount);
        VERIFY_ARE_EQUAL(4u, ws1.RunningCount);
        VERIFY_ARE_EQUAL(1u, ws1.AgyCount);
        VERIFY_ARE_EQUAL(1u, ws1.ClaudeCount);
        VERIFY_ARE_EQUAL(1u, ws1.CodexCount);
        VERIFY_ARE_EQUAL(4u, ws1.PlainTerminalCount);

        // Search matching child terminal title still surfaces parent workspace with zero child rows.
        model.SetSearchQuery(L"codex");
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 1 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(inputs[1].WorkspaceId, proj.Nodes[0].WorkspaceId);
        // Header totals remain global even while filtered.
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
        VERIFY_ARE_EQUAL(1u, proj.AttentionWorkspaceCount);

        // Attention filter shows only OrionJS while keeping global totals.
        model.SetSearchQuery(L"");
        model.SetFilterMode(SidebarFilterMode::Attention);
        proj = model.Project(inputs);
        VERIFY_ARE_EQUAL(size_t{ 1 }, proj.Nodes.size());
        VERIFY_ARE_EQUAL(inputs[0].WorkspaceId, proj.Nodes[0].WorkspaceId);
        VERIFY_ARE_EQUAL(2u, proj.TotalWorkspaceCount);
    }

    void WorkspaceSidebarTreeModelTests::InspectsLocalClaudeCodexAndAgyUsageBucketsAndCosts()
    {
        const auto tempRoot = std::filesystem::temp_directory_path() /
                              (L"winmux-usage-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        auto cleanup = wil::scope_exit([&]() noexcept {
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);
        });

        const auto claudeDir = tempRoot / L".claude" / L"projects" / L"demo";
        const auto codexDir = tempRoot / L".codex" / L"sessions" / L"2026";
        const auto agyDir = tempRoot / L".gemini" / L"antigravity-cli" / L"brain" / L"conv-1" / L".system_generated" / L"logs";
        std::filesystem::create_directories(claudeDir);
        std::filesystem::create_directories(codexDir);
        std::filesystem::create_directories(agyDir);

        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        const auto formatIsoUtc = [](const int64_t ms) {
            const std::time_t secs = static_cast<std::time_t>(ms / 1000ll);
            std::tm utcTm{};
            gmtime_s(&utcTm, &secs);
            char buf[64]{};
            sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", utcTm.tm_year + 1900, utcTm.tm_mon + 1, utcTm.tm_mday, utcTm.tm_hour, utcTm.tm_min, utcTm.tm_sec);
            return std::string{ buf };
        };
        const auto nowIso = formatIsoUtc(nowMs - 60'000ll);
        const auto resetIso = formatIsoUtc(nowMs + 2ll * 86'400'000ll + 3ll * 3'600'000ll);

        {
            std::ofstream out{ claudeDir / L"s1.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << nowIso
                << R"(","message":{"model":"claude-opus-4-6","usage":{"input_tokens":100000,"output_tokens":20000,"cache_read_input_tokens":800000,"cache_creation_input_tokens":100000}}})"
                << "\n";
        }
        {
            std::ofstream out{ codexDir / L"c1.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << nowIso << R"(","type":"turn_context","payload":{"model":"gpt-5.4"}})" << "\n";
            out << R"({"timestamp":")" << nowIso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":40000,"cached_input_tokens":20000,"output_tokens":5000,"total_tokens":45000}},"rate_limits":{"primary":{"used_percent":22,"window_minutes":300,"resets_at":")"
                << resetIso
                << R"("},"secondary":{"used_percent":55,"window_minutes":10080,"resets_at":")"
                << resetIso << R"("}}}})" << "\n";
            out << R"({"timestamp":")" << nowIso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":100000,"cached_input_tokens":60000,"output_tokens":15000,"total_tokens":115000}}}})"
                << "\n";
        }
        {
            std::ofstream out{ agyDir / L"transcript.jsonl", std::ios::binary };
            out << R"({"step_index":1,"type":"PLANNER_RESPONSE","created_at":")" << nowIso
                << R"(","model":"gemini-4-neon-xhigh","input_tokens":50000,"cache_read_tokens":150000,"output_tokens":10000})"
                << "\n";
        }

        const auto snap = WorkspaceUsageInspector::Inspect(tempRoot, nowMs);
        VERIFY_ARE_EQUAL(1'020'000ull, snap.Claude.Last24hTokens);
        VERIFY_ARE_EQUAL(80u, snap.Claude.CacheHitPercent);
        VERIFY_IS_TRUE(snap.Claude.EstimatedCostWeekUsd > 5.0);

        VERIFY_ARE_EQUAL(115'000ull, snap.Codex.Last24hTokens);
        VERIFY_IS_TRUE(snap.Codex.PrimaryLimit.Valid);
        VERIFY_IS_TRUE(snap.Codex.SecondaryLimit.Valid);
        VERIFY_ARE_EQUAL(22.0, snap.Codex.PrimaryLimit.UsedPercent);
        VERIFY_ARE_EQUAL(55.0, snap.Codex.SecondaryLimit.UsedPercent);

        VERIFY_ARE_EQUAL(210'000ull, snap.Agy.Last24hTokens);
        VERIFY_ARE_EQUAL(75u, snap.Agy.CacheHitPercent);
        VERIFY_ARE_EQUAL(1u, snap.Agy.Sessions7d);
        VERIFY_ARE_EQUAL(1u, snap.Agy.Turns7d);

        VERIFY_ARE_EQUAL(1'345'000ull, snap.TotalLast24hTokens);
        VERIFY_ARE_EQUAL(size_t{ 3 }, snap.Models24h.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"claude-opus-4-6" }, snap.Models24h[0].Model);
        VERIFY_ARE_EQUAL(std::wstring{ L"gemini-4-neon-xhigh" }, snap.Models24h[1].Model);
        VERIFY_ARE_EQUAL(std::wstring{ L"gpt-5.4" }, snap.Models24h[2].Model);

        VERIFY_ARE_EQUAL(std::wstring{ L"1.3M" }, WorkspaceUsageInspector::FormatTokens(snap.TotalLast24hTokens));
        VERIFY_ARE_EQUAL(std::wstring{ L"1.25B" }, WorkspaceUsageInspector::FormatTokens(1'250'000'000ull));
        VERIFY_ARE_EQUAL(std::wstring{ L"$48.20" }, WorkspaceUsageInspector::FormatUsd(48.2));
        VERIFY_IS_FALSE(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.SecondaryLimit.ResetsAtMs, nowMs).empty());
    }

    void WorkspaceSidebarTreeModelTests::InspectsVibeBarAccuracySqliteProtobufAndIncrementalCache()
    {
        const auto tempRoot = std::filesystem::temp_directory_path() /
                              (L"dubhe-usage-vibebar-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::filesystem::create_directories(tempRoot);
        auto cleanup = wil::scope_exit([&]() {
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);
        });

        const auto actualNowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
        // Use a scan clock 10s ahead of written file mtimes so files are outside the 2s hot-file grace window.
        const int64_t scanNowMs = actualNowMs + 10'000ll;
        const auto formatIsoUtc = [](const int64_t ms) {
            const std::time_t secs = static_cast<std::time_t>(ms / 1000ll);
            std::tm utcTm{};
            gmtime_s(&utcTm, &secs);
            char buf[64]{};
            sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", utcTm.tm_year + 1900, utcTm.tm_mon + 1, utcTm.tm_mday, utcTm.tm_hour, utcTm.tm_min, utcTm.tm_sec);
            return std::string{ buf };
        };
        const auto t1Iso = formatIsoUtc(actualNowMs - 120'000ll);
        const auto t2Iso = formatIsoUtc(actualNowMs - 60'000ll);
        const auto d15Iso = formatIsoUtc(actualNowMs - 15ll * 86'400'000ll);
        const auto resetIso = formatIsoUtc(actualNowMs + 3'600'000ll);

        // 1. Claude: third-party DeepSeek settings.json + streaming duplicate message.id (within & cross-file subagents/),
        //    <synthetic> skip, non-assistant skip, thinking_tokens split, and subagent session collapsing.
        const auto claudeRoot = tempRoot / L".claude";
        const auto claudeProj = claudeRoot / L"projects" / L"demo";
        const auto claudeSub = claudeProj / L"sess-alpha" / L"subagents";
        std::filesystem::create_directories(claudeSub);
        {
            std::ofstream out{ claudeRoot / L"settings.json", std::ios::binary };
            out << R"({"env":{"ANTHROPIC_BASE_URL":"https://api.deepseek.com/anthropic","ANTHROPIC_MODEL":"deepseek-chat"}})";
        }
        {
            std::ofstream out{ claudeProj / L"sess-alpha.jsonl", std::ios::binary };
            // Streaming partial (lower output) -> superseded by final chunk with same message.id
            out << R"({"type":"assistant","timestamp":")" << t1Iso
                << R"(","message":{"id":"msg_1","model":"deepseek-chat","usage":{"input_tokens":1000,"output_tokens":50,"cache_read_input_tokens":4000}}})" << "\n";
            out << R"({"type":"assistant","timestamp":")" << t2Iso
                << R"(","message":{"id":"msg_1","model":"deepseek-chat","usage":{"input_tokens":1000,"output_tokens":300,"output_tokens_details":{"thinking_tokens":100},"cache_read_input_tokens":4000,"cache_creation_input_tokens":500}}})" << "\n";
            // Synthetic entry -> skipped
            out << R"({"type":"assistant","timestamp":")" << t2Iso
                << R"(","message":{"id":"msg_syn","model":"<synthetic>","usage":{"input_tokens":99999,"output_tokens":99999}}})" << "\n";
            // Non-assistant entry -> skipped
            out << R"({"type":"user","timestamp":")" << t2Iso
                << R"(","message":{"id":"msg_usr","model":"deepseek-chat","usage":{"input_tokens":88888,"output_tokens":88888}}})" << "\n";
        }
        {
            std::ofstream out{ claudeSub / L"agent-1.jsonl", std::ios::binary };
            // Cross-file duplicate of msg_1 with lower output -> ignored
            out << R"({"type":"assistant","timestamp":")" << t1Iso
                << R"(","message":{"id":"msg_1","model":"deepseek-chat","usage":{"input_tokens":1000,"output_tokens":10,"cache_read_input_tokens":4000}}})" << "\n";
            // Distinct subagent turn -> collapsed into parent sess-alpha session count
            out << R"({"type":"assistant","timestamp":")" << t2Iso
                << R"(","message":{"id":"msg_2","model":"deepseek-chat","usage":{"input_tokens":200,"output_tokens":100}}})" << "\n";
        }

        // 2. Codex: >1.2MB file (zero 1MB tail truncation), last_token_usage, token_usage_record pairing,
        //    response_id dedup across sessions/ + archived_sessions/, foreign thread_id fork skip,
        //    duplicate snapshot suppression, LATEST rate_limits by timestamp, and 15-day-old 30d-only record.
        const auto codexSess = tempRoot / L".codex" / L"sessions" / L"2026";
        const auto codexArch = tempRoot / L".codex" / L"archived_sessions";
        std::filesystem::create_directories(codexSess);
        std::filesystem::create_directories(codexArch);
        {
            std::ofstream out{ codexSess / L"large.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << t1Iso << R"(","type":"session_meta","payload":{"id":"thread-main","model":"gpt-5.4"}})" << "\n";
            // Turn 1 BEFORE >1.2MB of filler (proves full streaming with zero 1MB tail truncation)
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"token_usage_record","payload":{"response_id":"resp_1","thread_id":"thread-main","usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000}}})" << "\n";
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000},"last_token_usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000}},"rate_limits":{"primary":{"used_percent":12,"window_minutes":300,"resets_at":")"
                << resetIso << R"("}}}})" << "\n";
            // Back-to-back duplicate snapshot -> suppressed
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000},"last_token_usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000}}}})" << "\n";
            // Forked foreign thread_id -> skipped along with its paired token_count
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"token_usage_record","payload":{"response_id":"resp_fork","thread_id":"thread-other","usage":{"input_tokens":40000,"cached_input_tokens":24000,"output_tokens":4000,"total_tokens":44000}}})" << "\n";
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"total_token_usage":{"input_tokens":50000,"cached_input_tokens":30000,"output_tokens":5000,"total_tokens":55000},"last_token_usage":{"input_tokens":40000,"cached_input_tokens":24000,"output_tokens":4000,"total_tokens":44000}}}})" << "\n";
            const std::string fillerLine = std::string(R"({"type":"response_item","payload":{"text":")") + std::string(2048, 'x') + R"("}})" + "\n";
            for (int i = 0; i < 620; ++i)
            {
                out << fillerLine;
            }
            // Newer rate_limits at end of file -> MUST win over 12%
            out << R"({"timestamp":")" << t2Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","rate_limits":{"primary":{"used_percent":67,"window_minutes":300,"resets_at":")"
                << resetIso << R"("}}}})" << "\n";
        }
        {
            std::ofstream out{ codexArch / L"arch.jsonl", std::ios::binary };
            out << R"({"timestamp":")" << t1Iso << R"(","type":"session_meta","payload":{"id":"thread-arch","model":"gpt-5.4"}})" << "\n";
            // Cross-file duplicate of resp_1 -> deduped
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"token_usage_record","payload":{"response_id":"resp_1","thread_id":"thread-arch","usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000}}})" << "\n";
            out << R"({"timestamp":")" << t1Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"last_token_usage":{"input_tokens":10000,"cached_input_tokens":6000,"output_tokens":1000,"reasoning_output_tokens":400,"total_tokens":11000}}}})" << "\n";
            // New resp_2 in last 24h
            out << R"({"timestamp":")" << t2Iso
                << R"(","type":"token_usage_record","payload":{"response_id":"resp_2","thread_id":"thread-arch","usage":{"input_tokens":5000,"cached_input_tokens":2000,"output_tokens":500,"total_tokens":5500}}})" << "\n";
            out << R"({"timestamp":")" << t2Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"last_token_usage":{"input_tokens":5000,"cached_input_tokens":2000,"output_tokens":500,"total_tokens":5500}}}})" << "\n";
            // 15-day-old record -> counted in 30d/MonthTokens, NOT in 7d/WeekTokens
            out << R"({"timestamp":")" << d15Iso
                << R"(","type":"token_usage_record","payload":{"response_id":"resp_old15","thread_id":"thread-arch","usage":{"input_tokens":2000,"cached_input_tokens":1000,"output_tokens":200,"total_tokens":2200}}})" << "\n";
            out << R"({"timestamp":")" << d15Iso
                << R"(","type":"event_msg","payload":{"type":"token_count","info":{"last_token_usage":{"input_tokens":2000,"cached_input_tokens":1000,"output_tokens":200,"total_tokens":2200}}}})" << "\n";
        }

        // 3. Antigravity (AGY): SQLite primary via system winsqlite3.dll (protobuf + proto3 gen_idx=0 + orchestrator alias + fork filter)
        //    AND transcript fallback (step_index dedup + DONE filter).
        const auto agyConvDir = tempRoot / L".gemini" / L"antigravity-cli" / L"conversations";
        const auto agyTrDir = tempRoot / L".gemini" / L"antigravity-cli" / L"brain" / L"conv-tr-2" / L".system_generated" / L"logs";
        std::filesystem::create_directories(agyConvDir);
        std::filesystem::create_directories(agyTrDir);

        bool builtSqliteFixture = false;
        if (HMODULE sqliteMod = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
        {
            auto freeSqlite = wil::scope_exit([&]() noexcept { FreeLibrary(sqliteMod); });
            using OpenFn = int(WINAPI*)(const char*, void**, int, const char*);
            using CloseFn = int(WINAPI*)(void*);
            using ExecFn = int(WINAPI*)(void*, const char*, void*, void*, char**);
            using PrepFn = int(WINAPI*)(void*, const char*, int, void**, const char**);
            using BindIntFn = int(WINAPI*)(void*, int, int);
            using BindBlobFn = int(WINAPI*)(void*, int, const void*, int, void(*)(void*));
            using StepFn = int(WINAPI*)(void*);
            using FinalizeFn = int(WINAPI*)(void*);

            const auto openFn = reinterpret_cast<OpenFn>(GetProcAddress(sqliteMod, "sqlite3_open_v2"));
            const auto closeFn = reinterpret_cast<CloseFn>(GetProcAddress(sqliteMod, "sqlite3_close"));
            const auto execFn = reinterpret_cast<ExecFn>(GetProcAddress(sqliteMod, "sqlite3_exec"));
            const auto prepFn = reinterpret_cast<PrepFn>(GetProcAddress(sqliteMod, "sqlite3_prepare_v2"));
            const auto bindIntFn = reinterpret_cast<BindIntFn>(GetProcAddress(sqliteMod, "sqlite3_bind_int"));
            const auto bindBlobFn = reinterpret_cast<BindBlobFn>(GetProcAddress(sqliteMod, "sqlite3_bind_blob"));
            const auto stepFn = reinterpret_cast<StepFn>(GetProcAddress(sqliteMod, "sqlite3_step"));
            const auto finalizeFn = reinterpret_cast<FinalizeFn>(GetProcAddress(sqliteMod, "sqlite3_finalize"));

            if (openFn && closeFn && execFn && prepFn && bindIntFn && bindBlobFn && stepFn && finalizeFn)
            {
                auto appendVarint = [](std::vector<uint8_t>& dst, uint64_t v) {
                    do
                    {
                        uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
                        v >>= 7;
                        if (v != 0)
                        {
                            b |= 0x80u;
                        }
                        dst.push_back(b);
                    } while (v != 0);
                };
                auto appendVarintField = [&](std::vector<uint8_t>& dst, uint32_t fieldNum, uint64_t val) {
                    appendVarint(dst, (static_cast<uint64_t>(fieldNum) << 3) | 0u);
                    appendVarint(dst, val);
                };
                auto appendBytesField = [&](std::vector<uint8_t>& dst, uint32_t fieldNum, const void* data, size_t len) {
                    appendVarint(dst, (static_cast<uint64_t>(fieldNum) << 3) | 2u);
                    appendVarint(dst, len);
                    const auto* bytes = static_cast<const uint8_t*>(data);
                    dst.insert(dst.end(), bytes, bytes + len);
                };

                // gen_metadata idx=0: field 1 -> { field 19: "gemini-pro-orchestrator-neon" } -> "gemini-4-neon"
                std::vector<uint8_t> genInner;
                const std::string orchModel = "gemini-pro-orchestrator-neon";
                appendBytesField(genInner, 19, orchModel.data(), orchModel.size());
                std::vector<uint8_t> genRoot;
                appendBytesField(genRoot, 1, genInner.data(), genInner.size());

                // Timestamp proto: { field 1: epochSeconds }
                std::vector<uint8_t> tsProto;
                appendVarintField(tsProto, 1, static_cast<uint64_t>((actualNowMs - 60'000ll) / 1000ll));

                // StepUsage proto: tag 1 (1018 model enum, MUST BE IGNORED), tag 2 (2000 in), tag 3 (900 billedOut),
                // tag 4 (500 cw), tag 5 (6000 cr), tag 9 (300 thinking), tag 10 (600 visibleOut) => total = 9400
                std::vector<uint8_t> usageProto;
                appendVarintField(usageProto, 1, 1018ull);
                appendVarintField(usageProto, 2, 2000ull);
                appendVarintField(usageProto, 3, 900ull);
                appendVarintField(usageProto, 4, 500ull);
                appendVarintField(usageProto, 5, 6000ull);
                appendVarintField(usageProto, 9, 300ull);
                appendVarintField(usageProto, 10, 600ull);

                // Own step: gen_ref omits tag 3 (proto3 default gen_idx=0) and sets tag 4 = "conv-sqlite-1"
                std::vector<uint8_t> ownGenRef;
                const std::string ownUuid = "conv-sqlite-1";
                appendBytesField(ownGenRef, 4, ownUuid.data(), ownUuid.size());
                std::vector<uint8_t> ownMeta;
                appendBytesField(ownMeta, 1, tsProto.data(), tsProto.size());
                appendBytesField(ownMeta, 9, usageProto.data(), usageProto.size());
                appendBytesField(ownMeta, 20, ownGenRef.data(), ownGenRef.size());

                // Forked step: tag 4 = "parent-other-uuid" -> MUST BE SKIPPED!
                std::vector<uint8_t> forkGenRef;
                const std::string forkUuid = "parent-other-uuid";
                appendBytesField(forkGenRef, 4, forkUuid.data(), forkUuid.size());
                std::vector<uint8_t> forkMeta;
                appendBytesField(forkMeta, 1, tsProto.data(), tsProto.size());
                appendBytesField(forkMeta, 9, usageProto.data(), usageProto.size());
                appendBytesField(forkMeta, 20, forkGenRef.data(), forkGenRef.size());

                const auto dbPathUtf8 = winrt::to_string((agyConvDir / L"conv-sqlite-1.db").wstring());
                void* db = nullptr;
                // SQLITE_OPEN_READWRITE (2) | SQLITE_OPEN_CREATE (4)
                if (openFn(dbPathUtf8.c_str(), &db, 6, nullptr) == 0 && db)
                {
                    auto closeDb = wil::scope_exit([&]() noexcept { closeFn(db); });
                    const char* schemaSql =
                        "CREATE TABLE gen_metadata (idx INTEGER PRIMARY KEY, data BLOB);"
                        "CREATE TABLE steps (idx INTEGER PRIMARY KEY, step_type INTEGER, status INTEGER, metadata BLOB);";
                    if (execFn(db, schemaSql, nullptr, nullptr, nullptr) == 0)
                    {
                        void* stmt = nullptr;
                        if (prepFn(db, "INSERT INTO gen_metadata (idx, data) VALUES (?, ?)", -1, &stmt, nullptr) == 0 && stmt)
                        {
                            auto fin = wil::scope_exit([&]() noexcept { finalizeFn(stmt); });
                            bindIntFn(stmt, 1, 0);
                            bindBlobFn(stmt, 2, genRoot.data(), static_cast<int>(genRoot.size()), nullptr);
                            stepFn(stmt);
                        }
                        auto insertStep = [&](int idx, const std::vector<uint8_t>& blob) {
                            void* s = nullptr;
                            if (prepFn(db, "INSERT INTO steps (idx, step_type, status, metadata) VALUES (?, 15, 3, ?)", -1, &s, nullptr) == 0 && s)
                            {
                                auto fin = wil::scope_exit([&]() noexcept { finalizeFn(s); });
                                bindIntFn(s, 1, idx);
                                bindBlobFn(s, 2, blob.data(), static_cast<int>(blob.size()), nullptr);
                                stepFn(s);
                            }
                        };
                        insertStep(1, ownMeta);
                        insertStep(2, forkMeta);
                        builtSqliteFixture = true;
                    }
                }
            }
        }
        VERIFY_IS_TRUE(builtSqliteFixture);

        const auto tr2Path = agyTrDir / L"transcript.jsonl";
        {
            std::ofstream out{ tr2Path, std::ios::binary };
            // Non-DONE skipped; duplicate step_index=1 keeps final record (1000 in + 3000 cr + 250 out + 150 reas = 4400)
            out << R"({"step_index":1,"type":"PLANNER_RESPONSE","status":"RUNNING","created_at":")" << t1Iso
                << R"(","model":"gemini-4-hydrogen","input_tokens":5000,"output_tokens":10})" << "\n";
            out << R"({"step_index":1,"type":"PLANNER_RESPONSE","status":"DONE","created_at":")" << t1Iso
                << R"(","model":"gemini-4-hydrogen","input_tokens":1000,"cache_read_tokens":3000,"output_tokens":200})" << "\n";
            out << R"({"step_index":1,"type":"PLANNER_RESPONSE","status":"DONE","created_at":")" << t2Iso
                << R"(","model":"gemini-4-hydrogen","input_tokens":1000,"cache_read_tokens":3000,"output_tokens":400,"thinking_tokens":150})" << "\n";
        }

        // Pass 1: Cold scan with persistent incremental cache
        const auto cachePath = tempRoot / L"usage-index-v1.json";
        const auto snap1 = WorkspaceUsageInspector::Inspect(tempRoot, scanNowMs, cachePath);

        // Claude assertions
        VERIFY_IS_TRUE(snap1.Claude.IsThirdPartyEndpoint);
        VERIFY_ARE_EQUAL(std::wstring{ L"DeepSeek" }, snap1.Claude.ApiEndpointLabel);
        VERIFY_ARE_EQUAL(std::wstring{ L"api.deepseek.com" }, snap1.Claude.ApiBaseUrlHost);
        VERIFY_ARE_EQUAL(6100ull, snap1.Claude.WeekTokens);
        VERIFY_ARE_EQUAL(1200ull, snap1.Claude.Breakdown7d.InputTokens);
        VERIFY_ARE_EQUAL(500ull, snap1.Claude.Breakdown7d.CacheWriteTokens);
        VERIFY_ARE_EQUAL(4000ull, snap1.Claude.Breakdown7d.CacheReadTokens);
        VERIFY_ARE_EQUAL(300ull, snap1.Claude.Breakdown7d.OutputTokens);
        VERIFY_ARE_EQUAL(100ull, snap1.Claude.Breakdown7d.ReasoningTokens);
        VERIFY_ARE_EQUAL(snap1.Claude.Breakdown7d.TotalTokens,
                         snap1.Claude.Breakdown7d.UncachedInputTokens() +
                             snap1.Claude.Breakdown7d.CacheReadTokens +
                             snap1.Claude.Breakdown7d.OutputTokens +
                             snap1.Claude.Breakdown7d.ReasoningTokens);
        VERIFY_ARE_EQUAL(1u, snap1.Claude.Sessions7d);
        VERIFY_ARE_EQUAL(2u, snap1.Claude.Turns7d);

        // Codex assertions (resp_1 = 11000, resp_2 = 5500 -> 7d = 16500; resp_old15 = 2200 -> 30d = 18700)
        VERIFY_ARE_EQUAL(16'500ull, snap1.Codex.WeekTokens);
        VERIFY_ARE_EQUAL(18'700ull, snap1.Codex.MonthTokens);
        VERIFY_ARE_EQUAL(7'000ull, snap1.Codex.Breakdown7d.InputTokens);
        VERIFY_ARE_EQUAL(8'000ull, snap1.Codex.Breakdown7d.CacheReadTokens);
        VERIFY_ARE_EQUAL(1'100ull, snap1.Codex.Breakdown7d.OutputTokens);
        VERIFY_ARE_EQUAL(400ull, snap1.Codex.Breakdown7d.ReasoningTokens);
        VERIFY_IS_TRUE(snap1.Codex.PrimaryLimit.Valid);
        VERIFY_ARE_EQUAL(67.0, snap1.Codex.PrimaryLimit.UsedPercent);

        // AGY assertions: SQLite conv-sqlite-1 (9400, gemini-4-neon) + transcript conv-tr-2 (4400, gemini-4-hydrogen) = 13800
        VERIFY_ARE_EQUAL(13'800ull, snap1.Agy.WeekTokens);
        VERIFY_ARE_EQUAL(3'000ull, snap1.Agy.Breakdown7d.InputTokens);
        VERIFY_ARE_EQUAL(500ull, snap1.Agy.Breakdown7d.CacheWriteTokens);
        VERIFY_ARE_EQUAL(9'000ull, snap1.Agy.Breakdown7d.CacheReadTokens);
        VERIFY_ARE_EQUAL(850ull, snap1.Agy.Breakdown7d.OutputTokens);
        VERIFY_ARE_EQUAL(450ull, snap1.Agy.Breakdown7d.ReasoningTokens);
        VERIFY_ARE_EQUAL(2u, snap1.Agy.Sessions7d);
        bool sawMappedNeon = false;
        for (const auto& m : snap1.Models7d)
        {
            if (m.Provider == L"agy" && m.Model == L"gemini-4-neon")
            {
                sawMappedNeon = true;
                VERIFY_ARE_EQUAL(9400ull, m.TotalTokens);
            }
        }
        VERIFY_IS_TRUE(sawMappedNeon);

        // DeepSeek cost check: 1M in ($0.28) + 1M cr ($0.028) + 1M out ($0.42) = $0.728
        const double dsCost = WorkspaceUsageInspector::EstimateCostUsd(L"claude", L"deepseek-chat", 1'000'000ull, 1'000'000ull, 1'000'000ull, 0ull, 0ull);
        VERIFY_IS_TRUE(std::abs(dsCost - 0.728) < 1e-6);

        // Incremental cache assertions: Pass 1 cold -> Pass 2 warm (100% cache hit!) -> Pass 3 modify 1 file (only 1 reparsed!)
        VERIFY_IS_TRUE(std::filesystem::exists(cachePath));
        VERIFY_IS_TRUE(snap1.ParsedFiles >= 5u);
        VERIFY_ARE_EQUAL(0u, snap1.CacheHitFiles);

        const auto snap2 = WorkspaceUsageInspector::Inspect(tempRoot, scanNowMs, cachePath);
        VERIFY_ARE_EQUAL(0u, snap2.ParsedFiles);
        VERIFY_ARE_EQUAL(snap1.ParsedFiles, snap2.CacheHitFiles);
        VERIFY_ARE_EQUAL(snap1.TotalWeekTokens, snap2.TotalWeekTokens);
        VERIFY_ARE_EQUAL(snap1.TotalMonthTokens, snap2.TotalMonthTokens);
        VERIFY_ARE_EQUAL(snap1.Claude.WeekTokens, snap2.Claude.WeekTokens);
        VERIFY_ARE_EQUAL(snap1.Codex.WeekTokens, snap2.Codex.WeekTokens);
        VERIFY_ARE_EQUAL(snap1.Agy.WeekTokens, snap2.Agy.WeekTokens);
        VERIFY_IS_TRUE(snap2.Codex.PrimaryLimit.Valid);
        VERIFY_ARE_EQUAL(67.0, snap2.Codex.PrimaryLimit.UsedPercent);

        // Append one new turn (+1200 tokens) to conv-tr-2/transcript.jsonl and re-scan
        {
            std::ofstream out{ tr2Path, std::ios::binary | std::ios::app };
            out << R"({"step_index":2,"type":"PLANNER_RESPONSE","status":"DONE","created_at":")" << t2Iso
                << R"(","model":"gemini-4-hydrogen","input_tokens":1000,"output_tokens":200})" << "\n";
        }
        const auto snap3 = WorkspaceUsageInspector::Inspect(tempRoot, scanNowMs + 5'000ll, cachePath);
        VERIFY_ARE_EQUAL(1u, snap3.ParsedFiles);
        VERIFY_ARE_EQUAL(snap1.ParsedFiles - 1u, snap3.CacheHitFiles);
        VERIFY_ARE_EQUAL(snap1.Agy.WeekTokens + 1200ull, snap3.Agy.WeekTokens);
    }

    void WorkspaceSidebarTreeModelTests::InspectsDeepSeekHarnessProjCacheAndIncrementalCache()
    {
        const auto actualNowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
        const int64_t scanNowMs = actualNowMs + 10'000ll;

        const auto tempRoot = std::filesystem::temp_directory_path() /
                              (L"dubhe_dsh_usage_test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(actualNowMs));
        const auto cleanup = wil::scope_exit([&]() noexcept {
            std::error_code ec;
            std::filesystem::remove_all(tempRoot, ec);
        });

        // Verify SidebarTreeModel counts DSH agents on workspace cards
        {
            WorkspaceSidebarTreeModel model;
            SidebarWorkspaceInput ws{};
            ws.WorkspaceId = _makeGuid(91);
            ws.Title = L"DSH Workspace";
            SidebarSurfaceInput sf{};
            sf.SurfaceId = _makeGuid(911);
            sf.Title = L"dsh-tui";
            sf.Panes.push_back(SidebarPaneInput{ 0, L"dsh", true, false, true, SidebarIconKind::Dsh, true });
            ws.Surfaces.push_back(std::move(sf));
            const auto proj = model.Project({ ws });
            VERIFY_ARE_EQUAL(size_t{ 1 }, proj.Nodes.size());
            VERIFY_ARE_EQUAL(1u, proj.Nodes[0].DshCount);
            VERIFY_ARE_EQUAL(0u, proj.Nodes[0].PlainTerminalCount);
        }

        // Write two DSH session_projcache files: one within 24h, one 15 days ago (30d only)
        const auto dshSessionsDir = tempRoot / L".dsh" / L"storages" / L"session_projcache" / L"sessions";
        std::filesystem::create_directories(dshSessionsDir);

        const int64_t recentPromptMs = actualNowMs - 60'000ll;
        const int64_t oldPromptMs = actualNowMs - 15ll * 86'400'000ll;

        const auto recentPath = dshSessionsDir / L"2b0eb3a5-ebc3-4326-8585-5176a3d9e790.json";
        {
            std::ofstream out{ recentPath, std::ios::binary };
            out << R"({"version":7,"record":{"identity":{"formatVersion":4,"createdAt":)" << (recentPromptMs - 30'000ll)
                << R"(,"cwd":"F:\\repo\\dubhe"},"rows":{"sessionListMetadata":{"val":{"blank":false,"lastPromptAt":)" << recentPromptMs
                << R"(}},"turnBoundary":{"val":{"openTurnStartSeq":null,"lastTurn":3}},"modelSelection":{"val":{"lastUsed":{"provider":"deepseek-official","model":"deepseek-flash"}}},"tokenUsage":{"val":{"totals":{"uncachedInputTokens":10000,"outputTokens":2000,"cacheReadTokens":40000,"cacheWriteTokens":0}}}}}})";
        }

        const auto oldPath = dshSessionsDir / L"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee.json";
        {
            std::ofstream out{ oldPath, std::ios::binary };
            out << R"({"version":7,"record":{"identity":{"formatVersion":4,"createdAt":)" << oldPromptMs
                << R"(,"cwd":"F:\\repo\\old"},"rows":{"sessionListMetadata":{"val":{"blank":false,"lastPromptAt":)" << oldPromptMs
                << R"(}},"turnBoundary":{"val":{"openTurnStartSeq":null,"lastTurn":2}},"modelSelection":{"val":{"lastUsed":{"provider":"deepseek-official","model":"deepseek-v4-pro"}}},"tokenUsage":{"val":{"totals":{"uncachedInputTokens":5000,"outputTokens":1000,"cacheReadTokens":14000,"cacheWriteTokens":0}}}}}})";
        }

        const auto cachePath = tempRoot / L"usage-index-v1.json";
        const auto snap1 = WorkspaceUsageInspector::Inspect(tempRoot, scanNowMs, cachePath);

        // Recent session: 10,000 uncached + 40,000 cacheRead + 2,000 output = 52,000 tokens (80% cache hit)
        VERIFY_ARE_EQUAL(52'000ull, snap1.Dsh.Last24hTokens);
        VERIFY_ARE_EQUAL(52'000ull, snap1.Dsh.WeekTokens);
        VERIFY_ARE_EQUAL(72'000ull, snap1.Dsh.MonthTokens);
        VERIFY_ARE_EQUAL(10'000ull, snap1.Dsh.Breakdown7d.InputTokens);
        VERIFY_ARE_EQUAL(40'000ull, snap1.Dsh.Breakdown7d.CacheReadTokens);
        VERIFY_ARE_EQUAL(2'000ull, snap1.Dsh.Breakdown7d.OutputTokens);
        VERIFY_ARE_EQUAL(80u, snap1.Dsh.CacheHitPercent);
        VERIFY_ARE_EQUAL(1u, snap1.Dsh.Sessions7d);
        VERIFY_ARE_EQUAL(2u, snap1.Dsh.Sessions30d);
        VERIFY_ARE_EQUAL(3u, snap1.Dsh.Turns7d);
        VERIFY_ARE_EQUAL(5u, snap1.Dsh.Turns30d);
        VERIFY_ARE_EQUAL(std::wstring{ L"deepseek-flash" }, snap1.Dsh.CurrentModel);
        VERIFY_ARE_EQUAL(52'000ull, snap1.TotalWeekTokens);
        VERIFY_ARE_EQUAL(72'000ull, snap1.TotalMonthTokens);
        VERIFY_ARE_EQUAL(52'000ull, snap1.BreakdownFor(L"7d", L"dsh").TotalTokens);
        VERIFY_ARE_EQUAL(52'000ull, snap1.BreakdownFor(L"7d", L"all").TotalTokens);

        // Cost check for provider=dsh
        const double dshCost = WorkspaceUsageInspector::EstimateCostUsd(L"dsh", L"deepseek-flash", 1'000'000ull, 1'000'000ull, 1'000'000ull, 0ull, 0ull);
        VERIFY_IS_TRUE(std::abs(dshCost - 0.728) < 1e-6);

        // Pass 2: 100% cache hit
        VERIFY_ARE_EQUAL(2u, snap1.ParsedFiles);
        const auto snap2 = WorkspaceUsageInspector::Inspect(tempRoot, scanNowMs, cachePath);
        VERIFY_ARE_EQUAL(0u, snap2.ParsedFiles);
        VERIFY_ARE_EQUAL(2u, snap2.CacheHitFiles);
        VERIFY_ARE_EQUAL(snap1.Dsh.WeekTokens, snap2.Dsh.WeekTokens);
        VERIFY_ARE_EQUAL(snap1.Dsh.MonthTokens, snap2.Dsh.MonthTokens);
    }
}
