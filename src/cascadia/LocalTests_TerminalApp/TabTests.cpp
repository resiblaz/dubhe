// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"

#include "../TerminalApp/TerminalPage.h"
#include "../TerminalApp/AgyAccountsPane.h"
#include "../TerminalApp/WorkspaceFeatureSet.h"
#include "../TerminalApp/WorkspaceAutomation.h"
#include "../TerminalApp/TerminalWindow.h"
#include "../TerminalApp/MinMaxCloseControl.h"
#include "../TerminalApp/TabRowControl.h"
#include "../TerminalApp/WorkspaceItemViewModel.h"
#include "../TerminalApp/WorkspaceGitBranch.h"
#include "../TerminalApp/WorkspaceAgentResume.h"
#include "../TerminalApp/WorkspaceListeningPorts.h"
#include "../TerminalApp/WorkspaceSidebar.h"
#include "../TerminalApp/ShortcutActionDispatch.h"
#include "../TerminalApp/Tab.h"
#include "../TerminalApp/CommandPalette.h"
#include "../TerminalApp/ContentManager.h"
#include "CppWinrtTailored.h"
#include <TerminalCore/ControlKeyStates.hpp>
#include <winrt/Microsoft.Terminal.Settings.Editor.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <winrt/Windows.UI.Xaml.Automation.Provider.h>

using namespace Microsoft::Console;
using namespace TerminalApp;
using namespace winrt::TerminalApp;
using namespace winrt::Microsoft::Terminal::Settings::Model;

using namespace WEX::Logging;
using namespace WEX::TestExecution;
using namespace WEX::Common;

using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Text;

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Windows::UI::Xaml;
    using IInspectable = Windows::Foundation::IInspectable;
}

namespace TerminalAppLocalTests
{
    namespace
    {
        struct WorkspaceDirectoryConnection :
            winrt::implements<WorkspaceDirectoryConnection, winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection>
        {
            void Initialize(const winrt::Windows::Foundation::Collections::ValueSet&) {}
            void Start() noexcept {}
            void WriteInput(const winrt::array_view<const char16_t> input) { Input.append(input.begin(), input.end()); }
            std::wstring Input;
            void Resize(uint32_t, uint32_t) noexcept {}
            void Close() noexcept {}
            winrt::guid SessionId() const noexcept { return {}; }
            winrt::Microsoft::Terminal::TerminalConnection::ConnectionState State() const noexcept
            {
                return winrt::Microsoft::Terminal::TerminalConnection::ConnectionState::Connected;
            }

            void ReportDirectory(const std::wstring_view path)
            {
                const auto output = std::wstring{ L"\x1b]9;9;" } + std::wstring{ path } + L"\x7";
                TerminalOutput.raise(winrt_wstring_to_array_view(output));
            }

            til::event<winrt::Microsoft::Terminal::TerminalConnection::TerminalOutputHandler> TerminalOutput;
            til::typed_event<winrt::Microsoft::Terminal::TerminalConnection::ITerminalConnection, winrt::Windows::Foundation::IInspectable> StateChanged;
        };

        winrt::Windows::Data::Json::JsonObject MakeWorkspaceAutomationRequest(
            const winrt::hstring& method,
            const winrt::guid& workspaceId,
            const std::optional<winrt::guid> surfaceId = std::nullopt,
            const std::optional<uint32_t> paneId = std::nullopt)
        {
            using namespace winrt::Windows::Data::Json;
            JsonObject params;
            params.Insert(L"workspaceId", JsonValue::CreateStringValue(Utils::GuidToPlainString(workspaceId)));
            if (surfaceId)
            {
                params.Insert(L"surfaceId", JsonValue::CreateStringValue(Utils::GuidToPlainString(surfaceId.value())));
            }
            if (paneId)
            {
                params.Insert(L"paneId", JsonValue::CreateNumberValue(paneId.value()));
            }
            JsonObject message;
            message.Insert(L"version", JsonValue::CreateNumberValue(1));
            message.Insert(L"id", JsonValue::CreateStringValue(L"surface-test"));
            message.Insert(L"method", JsonValue::CreateStringValue(method));
            message.Insert(L"params", params);
            return message;
        }

    }

    // TODO:microsoft/terminal#3838:
    // Unfortunately, these tests _WILL NOT_ work in our CI. We're waiting for
    // an updated TAEF that will let us install framework packages when the test
    // package is deployed. Until then, these tests won't deploy in CI.

    class TabTests
    {
        // For this set of tests, we need to activate some XAML content. For
        // release builds, the application runs as a centennial application,
        // which lets us run full trust, and means that we need to use XAML
        // Islands to host our UI. However, in these tests, we don't really need
        // to run full trust - we just need to get some UI elements created. So
        // we can just rely on the normal UWP activation to create us.
        //
        // IMPORTANTLY! When tests need to make XAML objects, or do XAML things,
        // make sure to use RunOnUIThread. This helper will dispatch a lambda to
        // be run on the UI thread.

        BEGIN_TEST_CLASS(TabTests)
            TEST_CLASS_PROPERTY(L"RunAs", L"UAP")
            TEST_CLASS_PROPERTY(L"UAP:AppXManifest", L"TestHostAppXManifest.xml")
        END_TEST_CLASS()

        // These four tests act as canary tests. If one of them fails, then they
        // can help you identify if something much lower in the stack has
        // failed.
        TEST_METHOD(EnsureTestsActivate);
        TEST_METHOD(TryCreateConnectionType);
        TEST_METHOD(TryCreateXamlObjects);
        TEST_METHOD(AgyAccountsPageOpensWithoutStartingASignIn);
        TEST_METHOD(AgyAccountsPageSelectsThroughTheProvider);
        TEST_METHOD(AgyAccountsPageConfirmsBeforeRemovingAccount);
        TEST_METHOD(AgyAccountsPageReusesSingleInstanceTabAndSidebarQuickSwitch);

        TEST_METHOD(TryInitializePage);

        TEST_METHOD(CreateSimpleTerminalXamlType);
        TEST_METHOD(CreateTerminalMuxXamlType);

        TEST_METHOD(CreateTerminalPage);
        TEST_METHOD(CreateWorkspaceSidebarXamlType);
        TEST_METHOD(WorkspaceSidebarAdaptsToWindowModes);
        TEST_METHOD(WorkspaceSidebarHidesDesktopUsageEntryPoints);
        TEST_METHOD(WorkspaceSidebarThreeLevelTreeAndCrossWorkspaceMove);
        TEST_METHOD(WorkspaceItemViewModelTracksTab);
        TEST_METHOD(WorkspaceGroupsMultipleTerminalSurfaces);
        TEST_METHOD(WorkspaceSurfaceShortcutActions);
        TEST_METHOD(WorkspaceSwitchShortcutActions);
        TEST_METHOD(WorkspaceSwitchStartupActions);
        TEST_METHOD(WorkspaceNumberInputRecognizesOrdinals);
        TEST_METHOD(WorkspaceNumberShortcutActions);
        TEST_METHOD(WorkspaceNumberShortcutTiming);
        TEST_METHOD(WorkspaceSurfaceTabBarShowsAltSwitchHintsAndMultiDigitPrefix);
        TEST_METHOD(WorkspaceSidebarHostsGlobalTabsInTitleBar);
        TEST_METHOD(WorkspaceAutomationRequiresSurfaceId);
        TEST_METHOD(WorkspaceAutomationTargetsExactSurface);
        TEST_METHOD(WorkspaceNamesSurviveSurfaceChangesAndRestore);
        TEST_METHOD(WorkspaceNamesRenameOverlayUpdatesTitleAndCloses);
        TEST_METHOD(WorkspaceNamesInlineRenameUpdatesWorkspaceAndSurfaces);
        TEST_METHOD(WorkspaceEnvironmentUsesAuthoritativeRoutingMetadata);
        TEST_METHOD(WorkspaceWorkingDirectoryDisplayIsFolderName);
        TEST_METHOD(WorkspaceWorkingDirectoryTracksFirstSurface);
        TEST_METHOD(WorkspaceWorkingDirectoryNewTerminalFollowsActiveSurface);
        TEST_METHOD(WorkspaceWorkingDirectoryNewTerminalFollowsActivePane);
        TEST_METHOD(WorkspaceWorkingDirectoryNewTerminalHonorsLaunchContext);
        TEST_METHOD(WorkspaceVimModeInputRouting);
        TEST_METHOD(WorkspaceVimModeSearchRouting);
        TEST_METHOD(WorkspaceClosingTerminalsKeepsSelectionValid);
        TEST_METHOD(WorkspaceGitBranchParsesStructuredOutput);
        TEST_METHOD(WorkspaceListeningPortsProjectMetadata);
        TEST_METHOD(WorkspaceAgentResumeRejectsUntrustedInput);
        TEST_METHOD(WorkspaceAgentAutoResumeBuildsSafeShellCommandsAndFiltersLiveProcesses);
        TEST_METHOD(WorkspaceProxyEnvironmentHonorsProfileOverridePrecedence);
        TEST_METHOD(WorkspaceSnapshotOmitsRuntimeProcessState);
        TEST_METHOD(WorkspaceSnapshotOpenIsNonConsuming);
        TEST_METHOD(WorkspaceSnapshotReopensInOwnWorkspace);
        TEST_METHOD(WorkspaceSnapshotRejectsUnsafeActions);
        TEST_METHOD(WorkspaceSnapshotSourceSurvivesContentAttach);
        TEST_METHOD(WorkspaceSnapshotStaleSourceIsCleared);
        TEST_METHOD(WorkspaceStatusPillTracksStructuredState);
        TEST_METHOD(WorkspaceLayoutPersistsMetadata);
        TEST_METHOD(WorkspaceNotificationBadgesTargetExactSurface);
        TEST_METHOD(WorkspaceNotificationBadgesFollowHistoryChanges);
        TEST_METHOD(WorkspaceNotificationStateTracksUnread);
        TEST_METHOD(WorkspaceNotificationRefreshIsBounded);
        TEST_METHOD(WorkspaceAgentStatePriorityJumpAndFocusTransition);
        TEST_METHOD(PaneAttentionState);

        TEST_METHOD(TryDuplicateBadTab);
        TEST_METHOD(TryDuplicateBadPane);

        TEST_METHOD(TryZoomPane);
        TEST_METHOD(MoveFocusFromZoomedPane);
        TEST_METHOD(CloseZoomedPane);

        TEST_METHOD(SwapPanes);

        TEST_METHOD(NextMRUTab);
        TEST_METHOD(VerifyCommandPaletteTabSwitcherOrder);
        TEST_METHOD(WorkspaceQuickJumpPalette);
        TEST_METHOD(WorkspaceQuickJumpPaletteActionsViewModel);

        TEST_METHOD(TestWindowRenameSuccessful);
        TEST_METHOD(TestWindowRenameFailure);

        TEST_METHOD(TestPreviewCommitScheme);
        TEST_METHOD(TestPreviewDismissScheme);
        TEST_METHOD(TestPreviewSchemeWhilePreviewing);

        TEST_METHOD(TestClampSwitchToTab);

        TEST_METHOD(TestNewTabArgsOverrideProfileSettings);

        TEST_CLASS_SETUP(ClassSetup)
        {
            return true;
        }

        TEST_METHOD_CLEANUP(MethodCleanup)
        {
            return true;
        }

    private:
        void _initializeTerminalPage(winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage>& page,
                                     CascadiaSettings initialSettings);
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> _commonSetup();
        winrt::com_ptr<winrt::TerminalApp::implementation::WindowProperties> _windowProperties;
        winrt::com_ptr<winrt::TerminalApp::implementation::ContentManager> _contentManager;
    };

    template<typename TFunction>
    void TestOnUIThread(const TFunction& function)
    {
        const auto result = RunOnUIThread(function);
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::EnsureTestsActivate()
    {
        // This test was originally used to ensure that XAML Islands was
        // initialized correctly. Now, it's used to ensure that the tests
        // actually deployed and activated. This test _should_ always pass.
        VERIFY_IS_TRUE(true);
    }

    void TabTests::TryCreateConnectionType()
    {
        // Verify we can create a WinRT type we authored
        // Just creating it is enough to know that everything is working.
        winrt::Microsoft::Terminal::TerminalConnection::EchoConnection conn{};
        VERIFY_IS_NOT_NULL(conn);
    }

    void TabTests::AgyAccountsPageOpensWithoutStartingASignIn()
    {
        VERIFY_SUCCEEDED(RunOnUIThread([]() {
            bool launched = false;
            auto pane = winrt::TerminalApp::implementation::MakeAgyAccountsPane([&launched]() {
                launched = true;
                return false;
            });
            VERIFY_IS_FALSE(pane.Title().empty());
            VERIFY_IS_TRUE(pane.GetNewTerminalArgs(winrt::TerminalApp::BuildStartupKind::Persist).Type() == L"agy-accounts");
            const auto panel = pane.GetRoot().as<ScrollViewer>().Content().as<StackPanel>();
            bool hasSignInTerminal = false;
            for (const auto& element : panel.Children())
            {
                if (const auto button = element.try_as<Button>())
                {
                    hasSignInTerminal = !winrt::unbox_value<winrt::hstring>(button.Content()).empty();
                }
            }
            VERIFY_IS_TRUE(hasSignInTerminal);
            pane.Close();
            VERIFY_IS_FALSE(launched);
        }));
    }

    void TabTests::AgyAccountsPageSelectsThroughTheProvider()
    {
        using namespace ::TerminalApp::AgyAccounts;
        struct Directory : AccountProvider
        {
            struct Transaction : SwitchTransaction
            {
                explicit Transaction(std::atomic<unsigned>& selections) : Selections{ selections } {}
                Availability FindTarget(std::wstring_view id) override { return id == L"B" ? Availability::Available : Availability::Missing; }
                std::optional<std::wstring> PreserveCurrent() override { return L"A"; }
                void Activate(std::wstring_view) override { ++Selections; }
                bool ConfirmActivation() noexcept override { return Selections == 1; }
                std::atomic<unsigned>& Selections;
            };

            AccountList List() override
            {
                return { { { L"A", L"Alice" }, { L"B", L"Bob" } }, Selections == 0 ? L"A" : L"B" };
            }
            std::wstring StartLogin(std::wstring_view) override { throw std::logic_error("unexpected add"); }
            LoginStatus PollLogin(std::wstring_view) override { throw std::logic_error("unexpected poll"); }
            void CancelLogin(std::wstring_view) override { throw std::logic_error("unexpected cancellation"); }
            QuotaStatus RefreshQuota(std::wstring_view) override { throw std::logic_error("unexpected quota query"); }
            void RemoveAccount(std::wstring_view) override { throw std::logic_error("unexpected removal"); }
            std::unique_ptr<SwitchTransaction> BeginSwitch() override { return std::make_unique<Transaction>(Selections); }
            std::atomic<unsigned> Selections{};
        };

        auto directory = std::make_shared<Directory>();
        winrt::TerminalApp::IPaneContent pane{ nullptr };
        UIElement previous{ nullptr };
        TestOnUIThread([&]() {
            pane = winrt::TerminalApp::implementation::MakeAgyAccountsPane([]() { return false; }, directory);
            const auto window = Window::Current();
            previous = window.Content();
            window.Content(pane.GetRoot());
            window.Activate();
        });
        const auto restore = wil::scope_exit([&]() {
            TestOnUIThread([&]() {
                pane.Close();
                Window::Current().Content(previous);
                pane = nullptr;
            });
        });

        const auto findByName = [](auto&& self, const UIElement& root, const std::wstring_view targetName) -> FrameworkElement {
            if (const auto fe = root.try_as<FrameworkElement>(); fe && fe.Name() == targetName)
            {
                return fe;
            }
            if (const auto border = root.try_as<Border>())
            {
                if (const auto child = border.Child())
                {
                    if (const auto found = self(self, child, targetName))
                    {
                        return found;
                    }
                }
            }
            else if (const auto panel = root.try_as<Panel>())
            {
                for (const auto& child : panel.Children())
                {
                    if (const auto found = self(self, child, targetName))
                    {
                        return found;
                    }
                }
            }
            return nullptr;
        };

        const auto waitForBob = [&](bool selected) {
            const auto deadline = GetTickCount64() + 5000;
            bool matched = false;
            while (GetTickCount64() < deadline && !matched)
            {
                TestOnUIThread([&]() {
                    const auto panel = pane.GetRoot().as<ScrollViewer>().Content().as<StackPanel>();
                    const auto list = findByName(findByName, panel, L"AgyAccountsList").try_as<StackPanel>();
                    if (!list || list.Children().Size() != 2)
                    {
                        return;
                    }
                    const auto card = list.Children().GetAt(1);
                    const auto label = findByName(findByName, card, L"AgyAccountPrimaryLabel").as<TextBlock>();
                    VERIFY_IS_TRUE(label.Text() == L"Bob");
                    const auto button = findByName(findByName, card, L"AgyAccountSelectButton").as<Button>();
                    matched = button.IsEnabled() != selected;
                    if (matched && !selected)
                    {
                        using namespace winrt::Windows::UI::Xaml::Automation;
                        const auto peer = Peers::FrameworkElementAutomationPeer::CreatePeerForElement(button);
                        peer.GetPattern(Peers::PatternInterface::Invoke).as<Provider::IInvokeProvider>().Invoke();
                    }
                });
                if (!matched)
                {
                    Sleep(10);
                }
            }
            return matched;
        };
        VERIFY_IS_TRUE(waitForBob(false));
        VERIFY_IS_TRUE(waitForBob(true));
        VERIFY_ARE_EQUAL(1u, directory->Selections.load());
    }

    void TabTests::AgyAccountsPageConfirmsBeforeRemovingAccount()
    {
        using namespace ::TerminalApp::AgyAccounts;
        struct Directory : AccountProvider
        {
            AccountList List() override
            {
                std::vector<Account> accounts;
                accounts.push_back({ L"A", L"alice@example.com" });
                if (!Removed.load())
                {
                    accounts.push_back({ L"B", L"bob@example.com" });
                }
                return { std::move(accounts), L"A" };
            }
            std::wstring StartLogin(std::wstring_view) override { throw std::logic_error("unexpected add"); }
            LoginStatus PollLogin(std::wstring_view) override { throw std::logic_error("unexpected poll"); }
            void CancelLogin(std::wstring_view) override { throw std::logic_error("unexpected cancel"); }
            QuotaStatus RefreshQuota(std::wstring_view) override { throw std::logic_error("unexpected quota"); }
            void RemoveAccount(std::wstring_view id) override
            {
                if (id == L"B")
                {
                    ++RemoveCalls;
                    Removed.store(true);
                }
            }
            std::unique_ptr<SwitchTransaction> BeginSwitch() override { throw std::logic_error("unexpected switch"); }
            std::atomic<bool> Removed{ false };
            std::atomic<unsigned> RemoveCalls{ 0 };
        };

        auto directory = std::make_shared<Directory>();
        winrt::TerminalApp::IPaneContent pane{ nullptr };
        UIElement previous{ nullptr };
        TestOnUIThread([&]() {
            pane = winrt::TerminalApp::implementation::MakeAgyAccountsPane([]() { return false; }, directory);
            const auto window = Window::Current();
            previous = window.Content();
            window.Content(pane.GetRoot());
            window.Activate();
        });
        const auto restore = wil::scope_exit([&]() {
            TestOnUIThread([&]() {
                pane.Close();
                Window::Current().Content(previous);
                pane = nullptr;
            });
        });

        const auto findByName = [](auto&& self, const UIElement& root, const std::wstring_view targetName) -> FrameworkElement {
            if (const auto fe = root.try_as<FrameworkElement>(); fe && fe.Name() == targetName)
            {
                return fe;
            }
            if (const auto border = root.try_as<Border>())
            {
                if (const auto child = border.Child())
                {
                    if (const auto found = self(self, child, targetName))
                    {
                        return found;
                    }
                }
            }
            else if (const auto panel = root.try_as<Panel>())
            {
                for (const auto& child : panel.Children())
                {
                    if (const auto found = self(self, child, targetName))
                    {
                        return found;
                    }
                }
            }
            return nullptr;
        };

        const auto invokeButton = [](const Button& button) {
            using namespace winrt::Windows::UI::Xaml::Automation;
            const auto peer = Peers::FrameworkElementAutomationPeer::CreatePeerForElement(button);
            peer.GetPattern(Peers::PatternInterface::Invoke).as<Provider::IInvokeProvider>().Invoke();
        };

        const auto waitForCardCount = [&](uint32_t expected) {
            const auto deadline = GetTickCount64() + 5000;
            while (GetTickCount64() < deadline)
            {
                bool ok = false;
                TestOnUIThread([&]() {
                    const auto panel = pane.GetRoot().as<ScrollViewer>().Content().as<StackPanel>();
                    const auto list = findByName(findByName, panel, L"AgyAccountsList").try_as<StackPanel>();
                    ok = list && list.Children().Size() == expected;
                });
                if (ok)
                {
                    return true;
                }
                Sleep(10);
            }
            return false;
        };

        VERIFY_IS_TRUE(waitForCardCount(2));

        // First click enters inline confirmation without removing.
        TestOnUIThread([&]() {
            const auto panel = pane.GetRoot().as<ScrollViewer>().Content().as<StackPanel>();
            const auto list = findByName(findByName, panel, L"AgyAccountsList").as<StackPanel>();
            const auto bobCard = list.Children().GetAt(1);
            const auto removeBtn = findByName(findByName, bobCard, L"AgyAccountRemoveButton").as<Button>();
            invokeButton(removeBtn);

            const auto cancelBtn = findByName(findByName, list.Children().GetAt(1), L"AgyAccountCancelRemoveButton").try_as<Button>();
            const auto confirmBtn = findByName(findByName, list.Children().GetAt(1), L"AgyAccountConfirmRemoveButton").try_as<Button>();
            VERIFY_IS_NOT_NULL(cancelBtn);
            VERIFY_IS_NOT_NULL(confirmBtn);
            VERIFY_ARE_EQUAL(0u, directory->RemoveCalls.load());

            // Cancel exits confirmation without removing.
            invokeButton(cancelBtn);
            VERIFY_IS_NULL(findByName(findByName, list.Children().GetAt(1), L"AgyAccountConfirmRemoveButton"));
            VERIFY_ARE_EQUAL(0u, directory->RemoveCalls.load());

            // Click Remove again, then Confirm -> actually removes Bob.
            invokeButton(findByName(findByName, list.Children().GetAt(1), L"AgyAccountRemoveButton").as<Button>());
            invokeButton(findByName(findByName, list.Children().GetAt(1), L"AgyAccountConfirmRemoveButton").as<Button>());
        });

        VERIFY_IS_TRUE(waitForCardCount(1));
        VERIFY_ARE_EQUAL(1u, directory->RemoveCalls.load());
    }

    void TabTests::AgyAccountsPageReusesSingleInstanceTabAndSidebarQuickSwitch()
    {
        using namespace ::TerminalApp::AgyAccounts;
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        const auto defaults = CascadiaSettings::LoadDefaults();
        const auto openAgyCommand = defaults.ActionMap().GetActionByID(L"Terminal.OpenAgyAccounts");
        VERIFY_IS_NOT_NULL(openAgyCommand);
        VERIFY_IS_FALSE(openAgyCommand.Name().empty());
        VERIFY_IS_NOT_NULL(openAgyCommand.ActionAndArgs());
        VERIFY_ARE_EQUAL(ShortcutAction::NewTab, openAgyCommand.ActionAndArgs().Action());
        const auto newTabArgs = openAgyCommand.ActionAndArgs().Args().try_as<NewTabArgs>();
        VERIFY_IS_NOT_NULL(newTabArgs);
        VERIFY_ARE_EQUAL(L"agy-accounts", newTabArgs.ContentArgs().Type());

        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        struct Directory : AccountProvider
        {
            AccountList List() override
            {
                return { { { L"A", L"alice@example.com" }, { L"B", L"bob@example.com", BobNeedsSignIn.load() } }, CurrentIsBob.load() ? L"B" : L"A" };
            }
            std::wstring StartLogin(std::wstring_view) override { throw std::logic_error("unexpected add"); }
            LoginStatus PollLogin(std::wstring_view) override { throw std::logic_error("unexpected poll"); }
            void CancelLogin(std::wstring_view) override { throw std::logic_error("unexpected cancel"); }
            QuotaStatus RefreshQuota(std::wstring_view) override { throw std::logic_error("unexpected quota"); }
            void RemoveAccount(std::wstring_view) override { throw std::logic_error("unexpected remove"); }
            std::unique_ptr<SwitchTransaction> BeginSwitch() override { throw std::logic_error("unexpected switch"); }
            ChangeSubscription Subscribe(ChangeCallback callback) override
            {
                std::lock_guard lock{ Mutex };
                Callback = std::move(callback);
                return { std::shared_ptr<int>(new int{}, [this](int* p) noexcept {
                    delete p;
                    std::lock_guard g{ Mutex };
                    Callback = {};
                }) };
            }
            void Notify()
            {
                ChangeCallback cb;
                {
                    std::lock_guard lock{ Mutex };
                    cb = Callback;
                }
                if (cb)
                {
                    cb();
                }
            }
            std::atomic<bool> CurrentIsBob{ false };
            std::atomic<bool> BobNeedsSignIn{ false };
            std::mutex Mutex;
            ChangeCallback Callback;
        };

        auto directory = std::make_shared<Directory>();
        UIElement previous{ nullptr };
        TestOnUIThread([&]() {
            const auto window = Window::Current();
            previous = window.Content();
            window.Content(*page);
            window.Activate();

            const auto sidebarImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(page->_workspaceSidebar);
            sidebarImpl->SetAgyAccountProvider(directory);

            const auto initialTabCount = page->_tabs.Size();
            page->OpenAgyAccountsUI();
            VERIFY_ARE_EQUAL(initialTabCount + 1, page->_tabs.Size());
            VERIFY_IS_NOT_NULL(page->_agyAccountsTab);

            // Second invocation reuses the existing tab rather than creating a duplicate.
            page->OpenAgyAccountsUI();
            VERIFY_ARE_EQUAL(initialTabCount + 1, page->_tabs.Size());
            VERIFY_ARE_EQUAL(page->_agyAccountsTab.TabViewItem(), page->_tabView.SelectedItem());

            // Removing the tab clears the singleton reference cleanly.
            page->_RemoveTab(page->_agyAccountsTab);
            VERIFY_IS_NULL(page->_agyAccountsTab);
            VERIFY_ARE_EQUAL(initialTabCount, page->_tabs.Size());
        });

        const auto restore = wil::scope_exit([&]() {
            TestOnUIThread([&]() {
                Window::Current().Content(previous);
                page = nullptr;
            });
        });

        std::wstring currentSuffix;
        const auto waitForQuickSwitchState = [&](const bool expectBobCurrent, const Visibility expectedDotVisibility) {
            const auto deadline = GetTickCount64() + 5000;
            while (GetTickCount64() < deadline)
            {
                bool matched = false;
                TestOnUIThread([&]() {
                    const auto agyButton = page->_workspaceSidebar.FindName(L"SidebarFooterAgyButton").try_as<Button>();
                    const auto attentionDot = page->_workspaceSidebar.FindName(L"SidebarFooterAgyAttentionDot").try_as<FrameworkElement>();
                    const auto listPanel = page->_workspaceSidebar.FindName(L"AgyQuickSwitchList").try_as<StackPanel>();
                    VERIFY_IS_NOT_NULL(agyButton);
                    VERIFY_IS_NULL(page->_workspaceSidebar.FindName(L"SidebarFooterAgyText"));
                    const auto footerName = std::wstring_view{ winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(agyButton) };
                    VERIFY_ARE_EQUAL(std::wstring_view::npos, footerName.find(L"alice"));
                    VERIFY_ARE_EQUAL(std::wstring_view::npos, footerName.find(L"bob"));

                    if (!attentionDot || attentionDot.Visibility() != expectedDotVisibility || !listPanel || listPanel.Children().Size() != 2u)
                    {
                        return;
                    }

                    const auto aliceRow = listPanel.Children().GetAt(0).try_as<Button>();
                    const auto bobRow = listPanel.Children().GetAt(1).try_as<Button>();
                    if (!aliceRow || !bobRow)
                    {
                        return;
                    }

                    const auto aliceName = std::wstring{ winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(aliceRow) };
                    const auto bobName = std::wstring{ winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(bobRow) };
                    constexpr std::wstring_view alicePrefix{ L"alice@example.com \u00B7 " };
                    constexpr std::wstring_view bobPrefix{ L"bob@example.com \u00B7 " };
                    if (aliceName.rfind(alicePrefix, 0) != 0 || bobName.rfind(bobPrefix, 0) != 0)
                    {
                        return;
                    }

                    if (!expectBobCurrent)
                    {
                        if (!aliceRow.IsEnabled() && bobRow.IsEnabled())
                        {
                            currentSuffix = aliceName.substr(alicePrefix.size());
                            matched = !currentSuffix.empty() && bobName.substr(bobPrefix.size()) != currentSuffix;
                        }
                    }
                    else
                    {
                        matched = aliceRow.IsEnabled() &&
                                  aliceName.substr(alicePrefix.size()) != currentSuffix &&
                                  bobName.substr(bobPrefix.size()) == currentSuffix;
                    }
                });
                if (matched)
                {
                    return true;
                }
                Sleep(10);
            }
            return false;
        };

        TestOnUIThread([&]() {
            const auto sidebarImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(page->_workspaceSidebar);
            sidebarImpl->_AgyQuickSwitchFlyout_Opening(nullptr, nullptr);
        });
        VERIFY_IS_TRUE(waitForQuickSwitchState(false, Visibility::Collapsed));

        directory->CurrentIsBob.store(true);
        directory->BobNeedsSignIn.store(true);
        directory->Notify();
        VERIFY_IS_TRUE(waitForQuickSwitchState(true, Visibility::Visible));
    }

    void TabTests::TryCreateXamlObjects()
    {
        auto result = RunOnUIThread([]() {
            VERIFY_IS_TRUE(true, L"Congrats! We're running on the UI thread!");

            auto v = winrt::Windows::ApplicationModel::Core::CoreApplication::GetCurrentView();
            VERIFY_IS_NOT_NULL(v, L"Ensure we have a current view");
            // Verify we can create a some XAML objects
            // Just creating all of them is enough to know that everything is working.
            winrt::Windows::UI::Xaml::Controls::UserControl controlRoot;
            VERIFY_IS_NOT_NULL(controlRoot, L"Try making a UserControl");
            winrt::Windows::UI::Xaml::Controls::Grid root;
            VERIFY_IS_NOT_NULL(root, L"Try making a Grid");
            winrt::Windows::UI::Xaml::Controls::SwapChainPanel swapChainPanel;
            VERIFY_IS_NOT_NULL(swapChainPanel, L"Try making a SwapChainPanel");
            winrt::Windows::UI::Xaml::Controls::Primitives::ScrollBar scrollBar;
            VERIFY_IS_NOT_NULL(scrollBar, L"Try making a ScrollBar");
        });

        VERIFY_SUCCEEDED(result);
    }

    void TabTests::CreateSimpleTerminalXamlType()
    {
        winrt::com_ptr<winrt::TerminalApp::implementation::MinMaxCloseControl> mmcc{ nullptr };

        auto result = RunOnUIThread([&mmcc]() {
            mmcc = winrt::make_self<winrt::TerminalApp::implementation::MinMaxCloseControl>();
            VERIFY_IS_NOT_NULL(mmcc);
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::CreateTerminalMuxXamlType()
    {
        winrt::com_ptr<winrt::TerminalApp::implementation::TabRowControl> tabRowControl{ nullptr };

        auto result = RunOnUIThread([&tabRowControl]() {
            tabRowControl = winrt::make_self<winrt::TerminalApp::implementation::TabRowControl>();
            VERIFY_IS_NOT_NULL(tabRowControl);
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::CreateTerminalPage()
    {
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };

        _windowProperties = winrt::make_self<winrt::TerminalApp::implementation::WindowProperties>();
        winrt::TerminalApp::WindowProperties props = *_windowProperties;

        _contentManager = winrt::make_self<winrt::TerminalApp::implementation::ContentManager>();
        winrt::TerminalApp::ContentManager contentManager = *_contentManager;

        auto result = RunOnUIThread([&page, props, contentManager]() {
            page = winrt::make_self<winrt::TerminalApp::implementation::TerminalPage>(props, contentManager);
            VERIFY_IS_NOT_NULL(page);
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::CreateWorkspaceSidebarXamlType()
    {
        auto result = RunOnUIThread([]() {
            const winrt::TerminalApp::WorkspaceSidebar sidebar{};
            VERIFY_IS_NOT_NULL(sidebar);
            VERIFY_IS_NOT_NULL(sidebar.WorkspaceList());
            VERIFY_IS_NOT_NULL(sidebar.NotificationHistory());
            VERIFY_ARE_EQUAL(0u, sidebar.NotificationHistory().Size());
            VERIFY_IS_TRUE(sidebar.ExpandedWidth() >= 180.0);
            VERIFY_IS_TRUE(sidebar.ExpandedWidth() <= 380.0);
            const auto resizeHandle = sidebar.FindName(L"ResizeHandle").as<winrt::Windows::UI::Xaml::Controls::Primitives::Thumb>();
            VERIFY_IS_NOT_NULL(resizeHandle);
            VERIFY_IS_TRUE(resizeHandle.IsTabStop());
            VERIFY_IS_FALSE(winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetName(resizeHandle).empty());
            VERIFY_IS_FALSE(winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetHelpText(resizeHandle).empty());
            VERIFY_IS_FALSE(winrt::Windows::UI::Xaml::Automation::AutomationProperties::GetHelpText(sidebar.WorkspaceList()).empty());
            const auto highContrastResources = sidebar.WorkspaceList().Resources().ThemeDictionaries().Lookup(winrt::box_value(L"HighContrast")).as<ResourceDictionary>();
            VERIFY_IS_NOT_NULL(highContrastResources);
            VERIFY_IS_TRUE(highContrastResources.HasKey(winrt::box_value(L"ListViewItemBackgroundSelected")));
            VERIFY_IS_TRUE(highContrastResources.HasKey(winrt::box_value(L"ListViewItemForegroundSelected")));
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::WorkspaceSidebarAdaptsToWindowModes()
    {
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        TestOnUIThread([&]() {
            VERIFY_IS_TRUE(page->_SidebarController().Enabled);
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSidebar.Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_IS_TRUE(page->_tabRow.WorkspaceSidebarMode());
            VERIFY_ARE_EQUAL(0.0, page->_tabView.Width());

            const auto sidebar = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(page->_workspaceSidebar);
            const auto tabRow = winrt::get_self<winrt::TerminalApp::implementation::TabRowControl>(page->_tabRow);
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceNewTabButton());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceNewTabIcon());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceNewTabDropdownButton());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceNotificationButton());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceSidebarToggleButton());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceQuickJumpButton());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceTitleBarBottomDivider());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceNewTabButton().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceQuickJumpButton().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceNewTabDropdownButton().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceTitleBarBottomDivider().Visibility());
            VERIFY_IS_TRUE(Grid::GetColumn(tabRow->WorkspaceNewTabButton()) < Grid::GetColumn(tabRow->WorkspaceQuickJumpButton()));
            VERIFY_IS_TRUE(Grid::GetColumn(tabRow->WorkspaceQuickJumpButton()) < Grid::GetColumn(tabRow->WorkspaceNewTabDropdownButton()));
            VERIFY_IS_NULL(page->_workspaceSidebar.FindName(L"NewWorkspaceButton"));
            const auto regularNewTabFlyout = page->_newTabButton.Flyout().as<MenuFlyout>();
            const auto workspaceNewTabFlyout = tabRow->WorkspaceNewTabDropdownButton().Flyout().as<MenuFlyout>();
            VERIFY_IS_NOT_NULL(workspaceNewTabFlyout);
            VERIFY_ARE_EQUAL(regularNewTabFlyout.Items().Size(), workspaceNewTabFlyout.Items().Size());

            const auto workspaceItem = page->_WorkspaceItems().GetAt(0);
            VERIFY_ARE_EQUAL(workspaceItem.Surfaces(), page->_workspaceSurfaceTabs.ItemsSource().as<IObservableVector<winrt::TerminalApp::Tab>>());
            VERIFY_ARE_EQUAL(workspaceItem.SourceTab(), page->_workspaceSurfaceTabs.SelectedItem().as<winrt::TerminalApp::Tab>());
            VERIFY_IS_NULL(page->FindName(L"WorkspaceSurfaceNewTabButton"));
            VERIFY_IS_NULL(page->FindName(L"WorkspaceQuickJumpButton"));
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_tabContent.Visibility());
            sidebar->ShowSwitchHints(true);
            const std::wstring_view shortcut{ workspaceItem.SwitchShortcutText() };
            const auto separator = shortcut.find_last_of(L'+');
            const std::wstring_view expectedHint = shortcut.substr(separator == std::wstring_view::npos ? 0 : separator + 1);
            VERIFY_IS_TRUE(expectedHint == std::wstring_view{ workspaceItem.SwitchShortcutHintText() });
            sidebar->ShowSwitchHints(false);
            VERIFY_IS_TRUE(workspaceItem.SwitchShortcutHintText().empty());

            const auto toggleSidebar = [&]() {
                return page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::ToggleWorkspaceSidebar, nullptr });
            };
            VERIFY_IS_TRUE(page->_workspaceSidebar.IsExpanded());
            VERIFY_IS_TRUE(toggleSidebar());
            VERIFY_IS_FALSE(page->_workspaceSidebar.IsExpanded());
            VERIFY_ARE_EQUAL(0.0, page->_workspaceSidebar.Width());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSidebar.WorkspaceList().Visibility());
            VERIFY_IS_TRUE(toggleSidebar());
            VERIFY_IS_TRUE(page->_workspaceSidebar.IsExpanded());
            page->_UpdateWorkspaceSidebarForWindowWidth(winrt::TerminalApp::implementation::WorkspaceSidebar::NarrowWindowThreshold - 1.0);
            VERIFY_IS_TRUE(sidebar->IsWindowNarrow());
            VERIFY_IS_TRUE(page->_workspaceSidebar.IsExpanded());
            VERIFY_IS_FALSE(sidebar->IsEffectivelyExpanded());
            VERIFY_IS_FALSE(page->_workspaceSidebar.FindName(L"ToggleButton").as<Button>().IsEnabled());
            VERIFY_IS_FALSE(toggleSidebar());

            page->_UpdateWorkspaceSidebarForWindowWidth(winrt::TerminalApp::implementation::WorkspaceSidebar::NarrowWindowThreshold);
            VERIFY_IS_FALSE(sidebar->IsWindowNarrow());
            VERIFY_IS_TRUE(sidebar->IsEffectivelyExpanded());
            VERIFY_IS_TRUE(page->_workspaceSidebar.FindName(L"ToggleButton").as<Button>().IsEnabled());

            page->SetFocusMode(true);
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSidebar.Visibility());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSurfaceTabBar.Visibility());
            page->SetFocusMode(false);
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSidebar.Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());

            page->SetShowTabsFullscreen(false);
            page->SetFullscreen(true);
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSidebar.Visibility());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSurfaceTabBar.Visibility());
            page->SetShowTabsFullscreen(true);
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSidebar.Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());
            page->SetFullscreen(false);
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSidebar.Visibility());
        });
    }

    void TabTests::WorkspaceSidebarHostsGlobalTabsInTitleBar()
    {
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        TestOnUIThread([&]() {
            const auto tabRow = winrt::get_self<winrt::TerminalApp::implementation::TabRowControl>(page->_tabRow);
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceGlobalTabs());
            VERIFY_IS_NOT_NULL(tabRow->WorkspaceGlobalTabsDivider());
            VERIFY_ARE_EQUAL(0u, page->_workspaceGlobalTabs.Size());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceGlobalTabs().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceGlobalTabsDivider().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());

            const auto ws1 = page->_WorkspaceItems().GetAt(0);
            const auto originalTitle = ws1.Title();
            const auto initialWorkspaceCount = page->_WorkspaceItems().Size();
            const auto initialSurfaceCount = ws1.SurfaceCount();

            // Open AGY Accounts -> appears in titlebar global tabs without polluting any workspace.
            page->OpenAgyAccountsUI();
            VERIFY_IS_NOT_NULL(page->_agyAccountsTab);
            VERIFY_ARE_EQUAL(1u, page->_workspaceGlobalTabs.Size());
            VERIFY_ARE_EQUAL(page->_agyAccountsTab, page->_workspaceGlobalTabs.GetAt(0));
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceGlobalTabs().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceGlobalTabsDivider().Visibility());
            VERIFY_ARE_EQUAL(page->_agyAccountsTab, tabRow->WorkspaceGlobalTabs().SelectedItem());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_ARE_EQUAL(initialWorkspaceCount, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(initialSurfaceCount, ws1.SurfaceCount());
            VERIFY_ARE_EQUAL(originalTitle, ws1.Title());
            VERIFY_IS_NULL(page->_WorkspaceItemForTab(page->_agyAccountsTab));
            VERIFY_IS_FALSE(ws1.IsSelected());

            // Open Settings -> also hosted in titlebar global tabs; singleton reused on second call.
            page->OpenSettingsUI();
            VERIFY_IS_NOT_NULL(page->_settingsTab);
            VERIFY_ARE_EQUAL(2u, page->_workspaceGlobalTabs.Size());
            VERIFY_ARE_EQUAL(page->_settingsTab, page->_workspaceGlobalTabs.GetAt(1));
            VERIFY_ARE_EQUAL(page->_settingsTab, tabRow->WorkspaceGlobalTabs().SelectedItem());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_ARE_EQUAL(initialWorkspaceCount, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(initialSurfaceCount, ws1.SurfaceCount());
            VERIFY_IS_NULL(page->_WorkspaceItemForTab(page->_settingsTab));

            page->OpenSettingsUI();
            VERIFY_ARE_EQUAL(2u, page->_workspaceGlobalTabs.Size());

            // Persisting layout while viewing a global tab only saves workspace terminals.
            const auto layout = page->GetWindowLayout();
            VERIFY_IS_NOT_NULL(layout);
            VERIFY_ARE_EQUAL(initialSurfaceCount, layout.WorkspaceIds().Size());
            VERIFY_ARE_EQUAL(initialSurfaceCount, layout.WorkspaceSurfaceIds().Size());

            // Returning to last active workspace (Scheme B active-tab toggle / sidebar click) restores surface bar
            // while keeping both global tabs open in the titlebar in their inactive state.
            VERIFY_IS_TRUE(page->_ReturnToLastActiveWorkspace());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_IS_TRUE(ws1.IsSelected());
            VERIFY_IS_NULL(tabRow->WorkspaceGlobalTabs().SelectedItem());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceGlobalTabs().Visibility());

            // Re-activating AGY Accounts switches back to the global tab, and opening a new terminal tab
            // attaches to the last active workspace rather than spawning a stray workspace.
            page->OpenAgyAccountsUI();
            VERIFY_ARE_EQUAL(page->_agyAccountsTab, page->_GetFocusedTab());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_SUCCEEDED(page->_OpenNewTab(NewTerminalArgs{}));
            VERIFY_ARE_EQUAL(initialWorkspaceCount, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(initialSurfaceCount + 1, ws1.SurfaceCount());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());
            VERIFY_IS_NULL(tabRow->WorkspaceGlobalTabs().SelectedItem());

            // Closing both global tabs collapses the titlebar global tab strip back to clean chrome.
            page->_RemoveTab(page->_settingsTab);
            VERIFY_IS_NULL(page->_settingsTab);
            VERIFY_ARE_EQUAL(1u, page->_workspaceGlobalTabs.Size());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceGlobalTabs().Visibility());

            page->_RemoveTab(page->_agyAccountsTab);
            VERIFY_IS_NULL(page->_agyAccountsTab);
            VERIFY_ARE_EQUAL(0u, page->_workspaceGlobalTabs.Size());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceGlobalTabs().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceGlobalTabsDivider().Visibility());
            VERIFY_ARE_EQUAL(Visibility::Visible, page->_workspaceSurfaceTabBar.Visibility());
        });
    }

    void TabTests::WorkspaceSidebarThreeLevelTreeAndCrossWorkspaceMove()
    {
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        TestOnUIThread([&]() {
            const auto sidebar = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(page->_workspaceSidebar);

            // Start with 1 Workspace and 1 Surface -> 1 flat workspace card row (no nested terminal tree).
            sidebar->RefreshTree();
            VERIFY_ARE_EQUAL(1u, sidebar->TreeRows().Size());
            const auto initialWorkspaceRow = sidebar->TreeRows().GetAt(0);
            VERIFY_ARE_EQUAL(winrt::TerminalApp::WorkspaceSidebarRowKind::Workspace, initialWorkspaceRow.Kind());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"1" }, initialWorkspaceRow.OrdinalText());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"1" }, initialWorkspaceRow.PlainTerminalCountText());

            // Repeated no-op RefreshTree must update in-place with zero row replacement and zero spurious PropertyChanged.
            uint32_t propertyChangedCount = 0;
            auto propRevoker = initialWorkspaceRow.PropertyChanged(winrt::auto_revoke, [&](auto&&, auto&&) {
                ++propertyChangedCount;
            });
            sidebar->RefreshTree();
            VERIFY_ARE_EQUAL(initialWorkspaceRow, sidebar->TreeRows().GetAt(0));
            VERIFY_ARE_EQUAL(0u, propertyChangedCount);
            propRevoker.revoke();

            // Split the active Surface -> sidebar stays flat (1 Workspace card), terminal count increases to 2.
            const auto firstTab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(firstTab);
            const auto initialPaneId = firstTab->GetActivePane()->Id().value();
            VERIFY_IS_TRUE(page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::SplitPane, SplitPaneArgs{ SplitType::Duplicate } }));
            const auto secondPaneId = firstTab->GetActivePane()->Id().value();
            VERIFY_ARE_NOT_EQUAL(initialPaneId, secondPaneId);

            sidebar->RefreshTree();
            VERIFY_ARE_EQUAL(1u, sidebar->TreeRows().Size());
            VERIFY_ARE_EQUAL(initialWorkspaceRow, sidebar->TreeRows().GetAt(0));
            VERIFY_ARE_EQUAL(winrt::hstring{ L"2" }, initialWorkspaceRow.PlainTerminalCountText());

            // Add a second surface in Workspace 1 and create Workspace 2 -> 2 flat workspace cards.
            const auto ws1 = page->_WorkspaceItems().GetAt(0);
            page->_OpenNewWorkspaceSurface(ws1);
            VERIFY_ARE_EQUAL(2u, ws1.SurfaceCount());
            const auto movedSurface = ws1.Surfaces().GetAt(1);
            page->_OpenNewWorkspace();
            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
            const auto ws2 = page->_WorkspaceItems().GetAt(1);

            sidebar->RefreshTree();
            VERIFY_ARE_EQUAL(2u, sidebar->TreeRows().Size());
            VERIFY_ARE_EQUAL(winrt::TerminalApp::WorkspaceSidebarRowKind::Workspace, sidebar->TreeRows().GetAt(0).Kind());
            VERIFY_ARE_EQUAL(winrt::TerminalApp::WorkspaceSidebarRowKind::Workspace, sidebar->TreeRows().GetAt(1).Kind());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"1" }, sidebar->TreeRows().GetAt(0).OrdinalText());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"2" }, sidebar->TreeRows().GetAt(1).OrdinalText());

            // Move surface from Workspace 1 into Workspace 2 and verify invariants.
            page->_WorkspaceMoveSurfaceRequested(movedSurface, ws2, std::nullopt);
            VERIFY_ARE_EQUAL(1u, ws1.SurfaceCount());
            VERIFY_ARE_EQUAL(2u, ws2.SurfaceCount());
            page->_workspaceFeatures->Workspaces().AssertInvariants(page->_tabs);

            // Ctrl+2 (holding Ctrl) then j/k navigates terminals in ws2 (Vim logic),
            // while releasing Ctrl disarms j/k so plain Ctrl+j is not intercepted.
            const auto bindings = CascadiaSettings::LoadDefaults().ActionMap().KeyBindings();
            for (const auto& binding : bindings)
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            const auto ctrl = Microsoft::Terminal::Core::ControlKeyStates::LeftCtrlPressed;
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('2', 3, true, ctrl));
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('2', 3, false, ctrl));
            const auto surfaceBeforeJ = page->_GetFocusedTab();
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('J', 36, true, ctrl));
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('J', 36, false, ctrl));
            VERIFY_ARE_NOT_EQUAL(surfaceBeforeJ, page->_GetFocusedTab());
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('K', 37, true, ctrl));
            VERIFY_IS_TRUE(page->_TryHandleWorkspaceNumberKey('K', 37, false, ctrl));
            VERIFY_ARE_EQUAL(surfaceBeforeJ, page->_GetFocusedTab());

            // Releasing Ctrl disarms Ctrl+j/k terminal navigation.
            VERIFY_IS_FALSE(page->_TryHandleWorkspaceNumberKey(VK_CONTROL, 29, false, {}));
            VERIFY_IS_FALSE(page->_TryHandleWorkspaceNumberKey('J', 36, true, ctrl));

            // Search filter narrows to matching workspace card; clearing restores both flat workspace cards.
            winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(ws1)->CustomName(L"AlphaOps");
            sidebar->SetSearchQueryForTests(L"alphaops");
            VERIFY_ARE_EQUAL(1u, sidebar->TreeRows().Size());
            VERIFY_ARE_EQUAL(ws1.WorkspaceId(), sidebar->TreeRows().GetAt(0).Workspace().WorkspaceId());
            sidebar->SetSearchQueryForTests(L"");
            VERIFY_ARE_EQUAL(2u, sidebar->TreeRows().Size());
        });
    }

    void TabTests::WorkspaceItemViewModelTracksTab()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto tab = page->_tabs.GetAt(0);
            const winrt::TerminalApp::WorkspaceItemViewModel item{ tab };

            VERIFY_ARE_EQUAL(tab.Title(), item.Title());
            VERIFY_IS_TRUE(std::wstring_view{ item.AutomationName() }.find(tab.Title()) != std::wstring_view::npos);
            VERIFY_ARE_EQUAL(tab.Icon(), item.Icon());
            VERIFY_IS_FALSE(item.IsPinned());

            tab.IsPinned(true);
            VERIFY_IS_TRUE(item.IsPinned());

            VERIFY_IS_TRUE(item.SwitchShortcutHintText().empty());
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            itemImpl->ShowSwitchShortcutHint(true);
            const std::wstring_view shortcut{ item.SwitchShortcutText() };
            const auto separator = shortcut.find_last_of(L'+');
            const std::wstring_view expectedHint = shortcut.substr(separator == std::wstring_view::npos ? 0 : separator + 1);
            VERIFY_IS_TRUE(expectedHint == std::wstring_view{ item.SwitchShortcutHintText() });
            itemImpl->ShowSwitchShortcutHint(false);
            VERIFY_IS_TRUE(item.SwitchShortcutHintText().empty());
        });
    }

    void TabTests::WorkspaceGroupsMultipleTerminalSurfaces()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto workspaceId = page->_WorkspaceItems().GetAt(0).WorkspaceId();

            page->_OpenNewTab(NewTerminalArgs{ 1 });

            VERIFY_ARE_EQUAL(2u, page->_tabs.Size());
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().Size());
            const auto item = page->_WorkspaceItems().GetAt(0);
            VERIFY_ARE_EQUAL(workspaceId, item.WorkspaceId());
            VERIFY_ARE_EQUAL(2u, item.SurfaceCount());
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(0), item.Surfaces().GetAt(0));
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(1), item.Surfaces().GetAt(1));
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(1), item.SourceTab());
            VERIFY_ARE_EQUAL(2u, page->_workspaceSurfaceTabs.Items().Size());
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(1), page->_workspaceSurfaceTabs.SelectedItem().as<winrt::TerminalApp::Tab>());

            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            const auto firstSurfaceId = itemImpl->SurfaceIdForTab(page->_tabs.GetAt(0));
            const auto secondSurfaceId = itemImpl->SurfaceIdForTab(page->_tabs.GetAt(1));
            VERIFY_IS_TRUE(firstSurfaceId != winrt::guid{});
            VERIFY_IS_TRUE(secondSurfaceId != winrt::guid{});
            VERIFY_IS_TRUE(firstSurfaceId != secondSurfaceId);
            page->_workspaceFeatures->Workspaces().AssertInvariants(page->_tabs);

            const auto layout = page->GetWindowLayout();
            VERIFY_ARE_EQUAL(2u, layout.WorkspaceStateVersion());
            VERIFY_ARE_EQUAL(2u, layout.WorkspaceIds().Size());
            VERIFY_ARE_EQUAL(workspaceId, layout.WorkspaceIds().GetAt(0));
            VERIFY_ARE_EQUAL(workspaceId, layout.WorkspaceIds().GetAt(1));
            VERIFY_ARE_EQUAL(firstSurfaceId, layout.WorkspaceSurfaceIds().GetAt(0));
            VERIFY_ARE_EQUAL(secondSurfaceId, layout.WorkspaceSurfaceIds().GetAt(1));
            VERIFY_ARE_EQUAL(secondSurfaceId, layout.ActiveWorkspaceSurfaceIds().GetAt(0));

            page->_OpenNewWorkspace();
            VERIFY_ARE_EQUAL(3u, page->_tabs.Size());
            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().GetAt(1).SurfaceCount());
            page->_workspaceFeatures->Workspaces().AssertInvariants(page->_tabs);
        });
    }


    void TabTests::WorkspaceAutomationRequiresSurfaceId()
    {
        using namespace winrt::Windows::Data::Json;
        using winrt::TerminalApp::implementation::WorkspaceAutomationProtocol;
        const winrt::guid workspaceId{ L"01020304-0506-4708-890a-0b0c0d0e0f10" };
        const winrt::guid surfaceId{ L"11111111-2222-4333-8444-555555555555" };
        for (const auto method : { L"pane.focus", L"pane.split", L"notification.create", L"notification.markRead", L"terminal.sendInput", L"terminal.readContent" })
        {
            const auto message = MakeWorkspaceAutomationRequest(method, workspaceId, surfaceId, 0);
            const auto params = message.GetNamedObject(L"params");
            if (std::wstring_view{ method } == L"notification.create")
            {
                params.Insert(L"title", JsonValue::CreateStringValue(L"Build"));
                params.Insert(L"body", JsonValue::CreateStringValue(L"Finished"));
            }
            if (std::wstring_view{ method } == L"terminal.sendInput")
            {
                params.Insert(L"text", JsonValue::CreateStringValue(L"echo ready\r"));
            }
            const auto parse = [&]() { return WorkspaceAutomationProtocol::ParseRequest(winrt::to_string(message.Stringify())); };
            const auto valid = parse();
            VERIFY_IS_TRUE(static_cast<bool>(valid));
            VERIFY_ARE_EQUAL(surfaceId, valid.Request->SurfaceId.value());
            params.Remove(L"surfaceId");
            VERIFY_ARE_EQUAL(std::string{ "invalid_params" }, parse().ErrorCode);
            for (const auto value : { JsonValue::CreateNullValue(), JsonValue::CreateNumberValue(0),
                                      JsonValue::CreateStringValue(L"not-a-guid"),
                                      JsonValue::CreateStringValue(L"00000000-0000-0000-0000-000000000000") })
            {
                params.Insert(L"surfaceId", value);
                VERIFY_ARE_EQUAL(std::string{ "invalid_params" }, parse().ErrorCode);
            }
        }
        const auto markAll = MakeWorkspaceAutomationRequest(L"notification.markRead", workspaceId);
        VERIFY_IS_TRUE(static_cast<bool>(WorkspaceAutomationProtocol::ParseRequest(winrt::to_string(markAll.Stringify()))));
        const auto unpairedSurface = MakeWorkspaceAutomationRequest(L"notification.markRead", workspaceId, surfaceId);
        VERIFY_ARE_EQUAL(std::string{ "invalid_params" }, WorkspaceAutomationProtocol::ParseRequest(winrt::to_string(unpairedSurface.Stringify())).ErrorCode);
    }

    void TabTests::WorkspaceAutomationTargetsExactSurface()
    {
        using namespace winrt::Windows::Data::Json;
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto firstTab = page->_tabs.GetAt(0);
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto secondTab = page->_GetFocusedTab();
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            const auto firstSurfaceId = itemImpl->SurfaceIdForTab(firstTab);
            const auto secondSurfaceId = itemImpl->SurfaceIdForTab(secondTab);
            const auto firstPane = page->_GetTabImpl(firstTab)->GetActivePane();
            const auto secondPane = page->_GetTabImpl(secondTab)->GetActivePane();
            VERIFY_ARE_EQUAL(0u, firstPane->Id().value());
            VERIFY_ARE_EQUAL(0u, secondPane->Id().value());
            const auto firstConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            const auto secondConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            firstPane->GetTerminalControl().Connection(*firstConnection);
            secondPane->GetTerminalControl().Connection(*secondConnection);
            for (const auto& pane : { firstPane, secondPane })
            {
                const auto core = _contentManager->TryLookupCore(pane->GetTerminalControl().ContentId()).Core();
                core.Initialize(600, 400, 1.0f);
            }
            firstConnection->TerminalOutput.raise(winrt_wstring_to_array_view(L"\x1b[2J\x1b[HFIRST-SURFACE"));
            secondConnection->TerminalOutput.raise(winrt_wstring_to_array_view(L"\x1b[2J\x1b[HSECOND-SURFACE"));
            const auto call = [&](const JsonObject& message) {
                return JsonObject::Parse(winrt::to_hstring(page->_workspaceFeatures->Automation()._HandleRequest(winrt::to_string(message.Stringify()))));
            };
            const auto send = MakeWorkspaceAutomationRequest(L"terminal.sendInput", item.WorkspaceId(), firstSurfaceId, 0);
            send.GetNamedObject(L"params").Insert(L"text", JsonValue::CreateStringValue(L"target-first\r"));
            const auto read = MakeWorkspaceAutomationRequest(L"terminal.readContent", item.WorkspaceId(), firstSurfaceId, 0);
            VERIFY_ARE_EQUAL(L"permission_denied", call(send).GetNamedObject(L"error").GetNamedString(L"code"));
            VERIFY_ARE_EQUAL(L"permission_denied", call(read).GetNamedObject(L"error").GetNamedString(L"code"));
            page->_currentWindowSettings().WorkspaceAutomationAllowInput(true);
            page->_currentWindowSettings().WorkspaceAutomationAllowContentRead(true);

            const auto list = call(MakeWorkspaceAutomationRequest(L"pane.list", item.WorkspaceId())).GetNamedObject(L"result");
            const auto panes = list.GetNamedArray(L"panes");
            VERIFY_ARE_EQUAL(2u, panes.Size());
            VERIFY_ARE_EQUAL(Utils::GuidToPlainString(firstSurfaceId), panes.GetObjectAt(0).GetNamedString(L"surfaceId"));
            VERIFY_ARE_EQUAL(Utils::GuidToPlainString(secondSurfaceId), panes.GetObjectAt(1).GetNamedString(L"surfaceId"));
            VERIFY_ARE_EQUAL(Utils::GuidToPlainString(secondSurfaceId), list.GetNamedString(L"activeSurfaceId"));
            VERIFY_IS_TRUE(call(send).GetNamedObject(L"result").GetNamedBoolean(L"accepted"));
            VERIFY_ARE_EQUAL(std::wstring{ L"target-first\r" }, firstConnection->Input);
            VERIFY_IS_TRUE(secondConnection->Input.empty());
            const auto result = call(read).GetNamedObject(L"result");
            VERIFY_ARE_EQUAL(Utils::GuidToPlainString(firstSurfaceId), result.GetNamedString(L"surfaceId"));
            const auto contentText = result.GetNamedString(L"text");
            const std::wstring_view text{ contentText };
            VERIFY_IS_TRUE(text.find(L"FIRST-SURFACE") != std::wstring_view::npos);
            VERIFY_IS_TRUE(text.find(L"SECOND-SURFACE") == std::wstring_view::npos);
            VERIFY_ARE_EQUAL(secondTab, page->_GetFocusedTab());

            // Marking one pane read must not clear a same-numbered pane in another surface.
            item.AddNotification(firstSurfaceId, 0, L"First", L"First notification");
            item.AddNotification(secondSurfaceId, 0, L"Second", L"Second notification");
            VERIFY_IS_TRUE(call(MakeWorkspaceAutomationRequest(L"notification.markRead", item.WorkspaceId(), firstSurfaceId, 0)).HasKey(L"result"));
            VERIFY_ARE_EQUAL(1u, item.UnreadCount());
            VERIFY_ARE_EQUAL(secondSurfaceId, item.LatestUnreadNotification().SurfaceId());

            VERIFY_IS_TRUE(call(MakeWorkspaceAutomationRequest(L"pane.focus", item.WorkspaceId(), firstSurfaceId, 0)).HasKey(L"result"));
            VERIFY_ARE_EQUAL(firstTab, page->_GetFocusedTab());
            page->_OpenNewWorkspace();
            const auto otherItem = page->_WorkspaceItems().GetAt(1);
            const auto otherSurfaceId = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(otherItem)->SurfaceIdForTab(otherItem.SourceTab());
            send.GetNamedObject(L"params").Insert(L"surfaceId", JsonValue::CreateStringValue(Utils::GuidToPlainString(otherSurfaceId)));
            VERIFY_ARE_EQUAL(L"pane_not_found", call(send).GetNamedObject(L"error").GetNamedString(L"code"));

            firstTab.Close();
            VERIFY_ARE_EQUAL(1u, item.SurfaceCount());
            send.GetNamedObject(L"params").Insert(L"surfaceId", JsonValue::CreateStringValue(Utils::GuidToPlainString(firstSurfaceId)));
            VERIFY_ARE_EQUAL(L"pane_not_found", call(send).GetNamedObject(L"error").GetNamedString(L"code"));
            VERIFY_ARE_EQUAL(L"pane_not_found", call(read).GetNamedObject(L"error").GetNamedString(L"code"));
            VERIFY_IS_TRUE(secondConnection->Input.empty(), L"A removed surface must never fall back to the remaining surface.");
        });
    }

    void TabTests::WorkspaceNamesRenameOverlayUpdatesTitleAndCloses()
    {
        auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto originalTitle = item.Title();

            // Workspace rename opens the in-tree modal TextBox overlay (never ContentDialog).
            page->_RenameWorkspace(item);
            VERIFY_IS_TRUE(page->_workspaceInputOverlayOpen);
            VERIFY_ARE_EQUAL(winrt::Windows::UI::Xaml::Visibility::Visible, page->WorkspaceInputOverlayRoot().Visibility());
            VERIFY_ARE_EQUAL(originalTitle, page->WorkspaceInputTextBox().Text());
            VERIFY_ARE_EQUAL(winrt::Windows::UI::Xaml::Visibility::Collapsed, page->WorkspaceInputErrorText().Visibility());

            page->WorkspaceInputTextBox().Text(L"Dubhe Core");
            page->_CommitWorkspaceInputModal();
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_ARE_EQUAL(winrt::Windows::UI::Xaml::Visibility::Collapsed, page->WorkspaceInputOverlayRoot().Visibility());
            VERIFY_ARE_EQUAL(L"Dubhe Core", item.Title());

            // Session configuration shows inline validation error on invalid input without closing.
            page->_WorkspaceConfigureAgentResumeRequested(nullptr, item);
            VERIFY_IS_TRUE(page->_workspaceInputOverlayOpen);
            page->WorkspaceInputTextBox().Text(L"not-a-uuid");
            page->_CommitWorkspaceInputModal();
            VERIFY_IS_TRUE(page->_workspaceInputOverlayOpen);
            VERIFY_ARE_EQUAL(winrt::Windows::UI::Xaml::Visibility::Visible, page->WorkspaceInputErrorText().Visibility());
            page->_CloseWorkspaceInputModal(true);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_ARE_EQUAL(winrt::Windows::UI::Xaml::Visibility::Collapsed, page->WorkspaceInputOverlayRoot().Visibility());

            page = nullptr;
        });
    }

    void TabTests::WorkspaceNamesInlineRenameUpdatesWorkspaceAndSurfaces()
    {
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        TestOnUIThread([&]() {
            const auto sidebar = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(page->_workspaceSidebar);
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            const auto originalWorkspaceTitle = item.Title();
            const auto originalCanDrag = page->_workspaceSidebar.WorkspaceList().CanDragItems();

            // 1. Workspace inline rename opens directly in the sidebar card without the modal overlay.
            page->_RenameWorkspace(item);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            const auto wsBox = sidebar->ActiveInlineRenameTextBox();
            VERIFY_IS_NOT_NULL(wsBox);
            VERIFY_ARE_EQUAL(Visibility::Visible, wsBox.Visibility());
            VERIFY_ARE_EQUAL(originalWorkspaceTitle, wsBox.Text());
            VERIFY_IS_FALSE(page->_workspaceSidebar.WorkspaceList().CanDragItems());

            // Committing unchanged text must not freeze the dynamic default title into CustomName.
            sidebar->CommitInlineRename(true);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, wsBox.Visibility());
            VERIFY_ARE_EQUAL(originalCanDrag, page->_workspaceSidebar.WorkspaceList().CanDragItems());
            VERIFY_IS_TRUE(itemImpl->CustomName().empty());

            // Committing trimmed custom text updates workspace title inline.
            page->_RenameWorkspace(item);
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            sidebar->ActiveInlineRenameTextBox().Text(L"  Dubhe Inline  ");
            sidebar->CommitInlineRename(true);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Dubhe Inline" }, item.Title());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Dubhe Inline" }, itemImpl->CustomName());

            // Cancelling discards edits.
            page->_RenameWorkspace(item);
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            sidebar->ActiveInlineRenameTextBox().Text(L"Discarded Workspace");
            sidebar->CancelInlineRename(true);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Dubhe Inline" }, item.Title());

            // Clearing with whitespace restores the default workspace title.
            page->_RenameWorkspace(item);
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            sidebar->ActiveInlineRenameTextBox().Text(L"   ");
            sidebar->CommitInlineRename(true);
            VERIFY_IS_TRUE(itemImpl->CustomName().empty());
            VERIFY_ARE_EQUAL(originalWorkspaceTitle, item.Title());

            // Collapsed (non-narrow) sidebar auto-expands for inline rename instead of popping a modal.
            sidebar->IsExpanded(false);
            VERIFY_IS_FALSE(sidebar->IsExpanded());
            page->_RenameWorkspace(item);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_IS_TRUE(sidebar->IsExpanded());
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            sidebar->CancelInlineRename(true);

            // 2. Default flat mode: surface rename edits inline in the top WorkspaceSurfaceTabs bar.
            const auto surface = item.SourceTab();
            const auto originalSurfaceTitle = surface.Title();
            page->_WorkspaceRenameSurfaceRequested(nullptr, surface);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_IS_TRUE(page->_IsInlineRenamingSurfaceTab());
            const auto tabBox = page->_ActiveSurfaceTabInlineRenameTextBox();
            VERIFY_IS_NOT_NULL(tabBox);
            VERIFY_ARE_EQUAL(Visibility::Visible, tabBox.Visibility());
            VERIFY_ARE_EQUAL(originalSurfaceTitle, tabBox.Text());

            tabBox.Text(L"  Build Runner  ");
            page->_CommitInlineRenameSurfaceTab(true);
            VERIFY_IS_FALSE(page->_IsInlineRenamingSurfaceTab());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabBox.Visibility());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Build Runner" }, surface.Title());

            // Cancelling top surface tab inline rename discards edits.
            VERIFY_IS_TRUE(page->_BeginInlineRenameSurfaceTab(surface));
            page->_ActiveSurfaceTabInlineRenameTextBox().Text(L"Discarded Surface");
            page->_CancelInlineRenameSurfaceTab(true);
            VERIFY_IS_FALSE(page->_IsInlineRenamingSurfaceTab());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Build Runner" }, surface.Title());

            // Clearing top surface tab inline rename resets to default tab title.
            VERIFY_IS_TRUE(page->_BeginInlineRenameSurfaceTab(surface));
            page->_ActiveSurfaceTabInlineRenameTextBox().Text(L"   ");
            page->_CommitInlineRenameSurfaceTab(true);
            VERIFY_ARE_EQUAL(originalSurfaceTitle, surface.Title());

            // 3. Tree mode: sidebar surface row edits inline directly in WorkspaceSidebar.
            sidebar->SetFlatWorkspaceModeForTests(false);
            sidebar->RefreshTree();
            page->_WorkspaceRenameSurfaceRequested(nullptr, surface);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);
            VERIFY_IS_TRUE(sidebar->IsInlineRenaming());
            VERIFY_IS_FALSE(page->_IsInlineRenamingSurfaceTab());
            const auto treeSurfaceBox = sidebar->ActiveInlineRenameTextBox();
            VERIFY_IS_NOT_NULL(treeSurfaceBox);
            VERIFY_ARE_EQUAL(Visibility::Visible, treeSurfaceBox.Visibility());
            treeSurfaceBox.Text(L"Tree Surface");
            sidebar->CommitInlineRename(true);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_ARE_EQUAL(winrt::hstring{ L"Tree Surface" }, surface.Title());
            sidebar->SetFlatWorkspaceModeForTests(true);

            // 4. Narrow window fallback: falls back to WorkspaceInputOverlayRoot when sidebar cannot expand.
            page->_UpdateWorkspaceSidebarForWindowWidth(winrt::TerminalApp::implementation::WorkspaceSidebar::NarrowWindowThreshold - 1.0);
            VERIFY_IS_TRUE(sidebar->IsWindowNarrow());
            page->_RenameWorkspace(item);
            VERIFY_IS_FALSE(sidebar->IsInlineRenaming());
            VERIFY_IS_TRUE(page->_workspaceInputOverlayOpen);
            page->_CloseWorkspaceInputModal(true);
            VERIFY_IS_FALSE(page->_workspaceInputOverlayOpen);

            page = nullptr;
        });
    }

    void TabTests::WorkspaceSidebarHidesDesktopUsageEntryPoints()
    {
        static constexpr std::wstring_view settingsJson{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "tabLayout": "workspaceSidebar",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name": "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "closeOnExit": "never"
                }
            ]
        })" };

        wchar_t prevEnvBuf[64]{};
        const auto prevEnvLen = GetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", prevEnvBuf, static_cast<DWORD>(std::size(prevEnvBuf)));
        const bool hadPrevEnv = prevEnvLen > 0 && prevEnvLen < std::size(prevEnvBuf);
        const std::wstring prevEnv{ hadPrevEnv ? std::wstring_view{ prevEnvBuf, prevEnvLen } : std::wstring_view{} };
        auto restoreEnv = wil::scope_exit([&]() {
            SetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", hadPrevEnv ? prevEnv.c_str() : nullptr);
        });

        // 1. Explicit opt-out via DUBHE_ENABLE_USAGE=0: buttons hidden, no scan, overlay blocked.
        SetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", L"0");
        CascadiaSettings settings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(settings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings);

        TestOnUIThread([&]() {
            VERIFY_IS_NULL(page->_workspaceSidebar.FindName(L"SidebarUsageButton"));
            VERIFY_IS_NULL(page->_workspaceSidebar.FindName(L"SidebarFooterUsageButton"));
            const auto flyoutUsageButton = page->_workspaceSidebar.FindName(L"AgyQuickSwitchUsageButton").try_as<Button>();
            const auto flyoutUsageDivider = page->_workspaceSidebar.FindName(L"AgyQuickSwitchUsageDivider").try_as<FrameworkElement>();
            VERIFY_IS_NOT_NULL(flyoutUsageButton);
            VERIFY_IS_NOT_NULL(flyoutUsageDivider);
            VERIFY_ARE_EQUAL(Visibility::Collapsed, flyoutUsageButton.Visibility());
            VERIFY_IS_FALSE(flyoutUsageButton.IsEnabled());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, flyoutUsageDivider.Visibility());

            VERIFY_IS_FALSE(page->_desktopUsageFeatureEnabled);
            VERIFY_ARE_EQUAL(0ull, page->_usageRefreshGeneration);
            VERIFY_IS_FALSE(page->_usageOverlayLoaded);
            VERIFY_IS_FALSE(page->_usageOverlayOpen);

            page->_ToggleUsageOverlay();
            page->_SetUsageOverlayOpen(true);
            VERIFY_ARE_EQUAL(0ull, page->_usageRefreshGeneration);
            VERIFY_IS_FALSE(page->_usageOverlayLoaded);
            VERIFY_IS_FALSE(page->_usageOverlayOpen);

            page = nullptr;
        });

        // 2. Default-enabled when DUBHE_ENABLE_USAGE is unset: usage entry lives inside the account flyout, overlay opens and toggles 24h / 7d / 30d cleanly.
        SetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", nullptr);
        CascadiaSettings defaultEnabledSettings{ settingsJson, {} };
        VERIFY_IS_NOT_NULL(defaultEnabledSettings);

        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> enabledPage{ nullptr };
        _initializeTerminalPage(enabledPage, defaultEnabledSettings);

        TestOnUIThread([&]() {
            VERIFY_IS_NULL(enabledPage->_workspaceSidebar.FindName(L"SidebarUsageButton"));
            VERIFY_IS_NULL(enabledPage->_workspaceSidebar.FindName(L"SidebarFooterUsageButton"));
            const auto flyoutUsageButton = enabledPage->_workspaceSidebar.FindName(L"AgyQuickSwitchUsageButton").try_as<Button>();
            const auto flyoutUsageDivider = enabledPage->_workspaceSidebar.FindName(L"AgyQuickSwitchUsageDivider").try_as<FrameworkElement>();
            const auto flyoutUsageSummary = enabledPage->_workspaceSidebar.FindName(L"AgyQuickSwitchUsageSummaryText").try_as<TextBlock>();
            VERIFY_IS_NOT_NULL(flyoutUsageButton);
            VERIFY_IS_NOT_NULL(flyoutUsageDivider);
            VERIFY_IS_NOT_NULL(flyoutUsageSummary);
            VERIFY_IS_TRUE(enabledPage->_desktopUsageFeatureEnabled);
            VERIFY_ARE_EQUAL(Visibility::Visible, flyoutUsageButton.Visibility());
            VERIFY_IS_TRUE(flyoutUsageButton.IsEnabled());
            VERIFY_ARE_EQUAL(Visibility::Visible, flyoutUsageDivider.Visibility());

            const auto sidebarImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceSidebar>(enabledPage->_workspaceSidebar);
            sidebarImpl->UpdateUsageFooterSummary(L"Last 24h \u00B7 42K tokens");
            VERIFY_ARE_EQUAL(L"Last 24h \u00B7 42K tokens", flyoutUsageSummary.Text());

            enabledPage->_SetUsageOverlayOpen(true);
            VERIFY_IS_TRUE(enabledPage->_usageOverlayLoaded);
            VERIFY_IS_TRUE(enabledPage->_usageOverlayOpen);
            VERIFY_ARE_EQUAL(std::wstring{ L"24h" }, enabledPage->_usageRange);

            enabledPage->_UsageRange7d_Click(nullptr, nullptr);
            VERIFY_ARE_EQUAL(std::wstring{ L"7d" }, enabledPage->_usageRange);
            enabledPage->_UsageRange30d_Click(nullptr, nullptr);
            VERIFY_ARE_EQUAL(std::wstring{ L"30d" }, enabledPage->_usageRange);
            enabledPage->_UsageRange1d_Click(nullptr, nullptr);
            VERIFY_ARE_EQUAL(std::wstring{ L"24h" }, enabledPage->_usageRange);

            enabledPage->_SetUsageOverlayOpen(false);
            VERIFY_IS_FALSE(enabledPage->_usageOverlayOpen);

            enabledPage = nullptr;
        });
    }

    void TabTests::WorkspaceNamesSurviveSurfaceChangesAndRestore()
    {
        auto page = _commonSetup();
        WindowLayout layout{ nullptr };
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto firstTab = page->_GetFocusedTab();
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto secondTab = page->_GetFocusedTab();
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            itemImpl->CustomName(L"Project Alpha");
            page->FocusTab(firstTab);
            VERIFY_ARE_EQUAL(L"Project Alpha", item.Title());
            page->FocusTab(secondTab);
            page->_GetTabImpl(secondTab)->SetTabText(L"Terminal Beta");
            VERIFY_ARE_EQUAL(L"Project Alpha", item.Title());
            VERIFY_IS_TRUE(itemImpl->MoveSurface(secondTab, 0));
            page->_SynchronizeFlatTabOrder();
            firstTab.Close();
            VERIFY_ARE_EQUAL(L"Project Alpha", item.Title());
            itemImpl->CustomName(L"");
            VERIFY_ARE_EQUAL(L"Terminal Beta", item.Title());
            itemImpl->CustomName(L"Project Alpha");
            page->_OpenNewWorkspace();
            const auto otherItem = page->_WorkspaceItems().GetAt(1);
            winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(otherItem)->CustomName(L"Project Gamma");
            page->_ToggleWorkspacePin(otherItem.SourceTab());
            layout = WindowLayout::FromJson(WindowLayout::ToJson(page->GetWindowLayout()));
            VERIFY_ARE_EQUAL(L"Project Gamma", layout.WorkspaceNames().GetAt(0));
            VERIFY_ARE_EQUAL(L"Project Alpha", layout.WorkspaceNames().GetAt(1));
            // Window.Content still owns the page. Release our test-thread
            // reference now so replacing Window.Content tears it down on the
            // UI thread, where its XAML timers must be stopped.
            page = nullptr;
        });

        const auto restoredPage = _commonSetup();
        const auto restored = std::make_shared<bool>(false);
        TestOnUIThread([&]() {
            restoredPage->_SidebarController().Enabled = true;
            restoredPage->_tabs.GetAt(0).Close();
            restoredPage->SetStartupWorkspaceState(layout.WorkspaceStateVersion(), wil::to_vector(layout.WorkspaceIds()),
                                                    wil::to_vector(layout.PinnedWorkspaceIndices()), {},
                                                    wil::to_vector(layout.WorkspaceSurfaceIds()), wil::to_vector(layout.ActiveWorkspaceSurfaceIds()),
                                                    wil::to_vector(layout.WorkspaceNames()));
            restoredPage->ProcessStartupActions(wil::to_vector(layout.TabLayout()), {}, {}, [restored]() { *restored = true; });
        });
        bool finished{};
        for (uint32_t attempt = 0; attempt < 500 && !finished; ++attempt)
        {
            TestOnUIThread([&]() { finished = *restored && !restoredPage->_SessionRestore().Restoring; });
            if (!finished)
            {
                Sleep(10);
            }
        }
        VERIFY_IS_TRUE(finished);
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(2u, restoredPage->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(L"Project Gamma", restoredPage->_WorkspaceItems().GetAt(0).Title());
            VERIFY_ARE_EQUAL(L"Project Alpha", restoredPage->_WorkspaceItems().GetAt(1).Title());
            const auto alpha = restoredPage->_WorkspaceItems().GetAt(1);
            VERIFY_ARE_EQUAL(L"Terminal Beta", alpha.SourceTab().Title());
            restoredPage->_OpenNewWorkspaceSurface(alpha);
            VERIFY_ARE_EQUAL(L"Project Alpha", alpha.Title());
        });
    }

    void TabTests::WorkspaceSnapshotReopensInOwnWorkspace()
    {
        const auto page = _commonSetup();
        const winrt::guid snapshotId{ L"10101010-2020-4030-8040-505050505050" };
        WorkspaceSnapshot snapshot{};
        winrt::guid unrelatedId{};
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto firstTab = page->_GetFocusedTab();
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto secondTab = page->_GetFocusedTab();
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            itemImpl->CustomName(L"Saved Project Alpha");
            page->_ToggleWorkspacePin(firstTab);
            std::vector<ActionAndArgs> actions;
            std::vector<winrt::guid> surfaceIds;
            for (const auto& tab : item.Surfaces())
            {
                const auto tabActions = page->_GetTabImpl(tab)->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Snapshot);
                actions.insert(actions.end(), tabActions.begin(), tabActions.end());
                surfaceIds.emplace_back(itemImpl->SurfaceIdForTab(tab));
            }
            snapshot.Version(WorkspaceSnapshot::CurrentSchemaVersion());
            snapshot.Id(snapshotId);
            snapshot.WorkspaceId(item.WorkspaceId());
            snapshot.Name(item.Title());
            snapshot.CreatedAt(1);
            snapshot.UpdatedAt(1);
            snapshot.Actions(winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)));
            snapshot.SurfaceIds(winrt::single_threaded_vector<winrt::guid>(std::move(surfaceIds)));
            snapshot.ActiveSurfaceId(itemImpl->SurfaceIdForTab(firstTab));
            snapshot.Pinned(true);
            snapshot.AgentResumeEntries(winrt::single_threaded_vector<AgentResumeInfo>());
            page->_OpenNewWorkspace();
            unrelatedId = page->_WorkspaceItemForTab(page->_GetFocusedTab()).WorkspaceId();
            firstTab.Close();
            secondTab.Close();
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().Size());
        });
        const auto state = ApplicationState::SharedInstance();
        state.RemoveWorkspaceSnapshot(snapshotId);
        const auto cleanup = wil::scope_exit([&]() { state.RemoveWorkspaceSnapshot(snapshotId); });
        VERIFY_IS_TRUE(state.SaveWorkspaceSnapshot(snapshot));
        TestOnUIThread([&]() { page->OpenWorkspaceSnapshot(snapshotId, false); });
        bool opened{};
        for (uint32_t attempt = 0; attempt < 500 && !opened; ++attempt)
        {
            TestOnUIThread([&]() {
                const auto index = page->_FindWorkspaceIndex(snapshot.WorkspaceId());
                opened = index && page->_WorkspaceItems().GetAt(index.value()).SurfaceCount() == 2 &&
                         !page->_SessionRestore().Restoring && !page->_SessionRestore().SnapshotReplayInFlight;
            });
            if (!opened)
            {
                Sleep(10);
            }
        }
        VERIFY_IS_TRUE(opened);
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
            const auto item = page->_WorkspaceItems().GetAt(page->_FindWorkspaceIndex(snapshot.WorkspaceId()).value());
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_ARE_EQUAL(L"Saved Project Alpha", item.Title());
            VERIFY_IS_TRUE(item.IsPinned());
            VERIFY_ARE_EQUAL(snapshotId, itemImpl->SourceSnapshotId().value());
            VERIFY_ARE_EQUAL(snapshot.Revision(), itemImpl->SourceSnapshotRevision());
            VERIFY_ARE_EQUAL(snapshot.ActiveSurfaceId(), itemImpl->SurfaceIdForTab(page->_GetFocusedTab()));
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().GetAt(page->_FindWorkspaceIndex(unrelatedId).value()).SurfaceCount());
            page->_workspaceFeatures->Workspaces().AssertInvariants(page->_tabs);
        });
    }

    void TabTests::WorkspaceSurfaceShortcutActions()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            page->_OpenNewWorkspace();
            page->_OpenNewTab(NewTerminalArgs{ 2 });

            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
            const auto workspace = page->_WorkspaceItems().GetAt(1);
            VERIFY_ARE_EQUAL(2u, workspace.SurfaceCount());

            const auto switchSurface = [&](const uint32_t index) {
                const SwitchToWorkspaceSurfaceArgs shortcutArgs{ index };
                return page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::SwitchToWorkspaceSurface, shortcutArgs });
            };

            VERIFY_IS_TRUE(switchSurface(0));
            VERIFY_ARE_EQUAL(workspace.Surfaces().GetAt(0), page->_GetFocusedTab());
            VERIFY_IS_TRUE(switchSurface(1));
            VERIFY_ARE_EQUAL(workspace.Surfaces().GetAt(1), page->_GetFocusedTab());

            const auto selectedTab = page->_GetFocusedTab();
            VERIFY_IS_TRUE(switchSurface(8));
            VERIFY_ARE_EQUAL(selectedTab, page->_GetFocusedTab());

            page->_SidebarController().Enabled = false;
            VERIFY_IS_FALSE(switchSurface(0));
            VERIFY_ARE_EQUAL(selectedTab, page->_GetFocusedTab());
            page->_SidebarController().Enabled = true;

            const auto workspaceCount = page->_WorkspaceItems().Size();
            const auto surfaceCount = workspace.SurfaceCount();
            const NewTabArgs newTabArgs{ NewTerminalArgs{} };
            VERIFY_IS_TRUE(page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::NewTab, newTabArgs }));
            VERIFY_ARE_EQUAL(workspaceCount, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(surfaceCount + 1, workspace.SurfaceCount());

            VERIFY_IS_TRUE(page->_actionDispatch->DoAction(ActionAndArgs{ ShortcutAction::NewWorkspace, nullptr }));
            VERIFY_ARE_EQUAL(workspaceCount + 1, page->_WorkspaceItems().Size());
            const auto newWorkspace = page->_WorkspaceItemForTab(page->_GetFocusedTab());
            VERIFY_IS_NOT_NULL(newWorkspace);
            VERIFY_ARE_EQUAL(1u, newWorkspace.SurfaceCount());
            VERIFY_IS_TRUE(workspace.WorkspaceId() != newWorkspace.WorkspaceId());
        });
    }

    void TabTests::WorkspaceSwitchShortcutActions()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            // The synthetic setup has no inbox settings. Exercise the actual
            // shipping bindings rather than duplicating them in this fixture.
            const auto bindings = CascadiaSettings::LoadDefaults().ActionMap().KeyBindings();
            for (const auto& binding : bindings)
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            page->_OpenNewWorkspace();
            page->_OpenNewTab(NewTerminalArgs{ 2 });
            const auto first = page->_WorkspaceItems().GetAt(0);
            const auto second = page->_WorkspaceItems().GetAt(1);
            VERIFY_ARE_EQUAL(2u, first.SurfaceCount());
            VERIFY_ARE_EQUAL(2u, second.SurfaceCount());

            const auto press = [&](const VirtualKeyModifiers modifiers, const int32_t key) {
                VERIFY_IS_TRUE(page->_bindings->TryKeyChord({ modifiers, key, 0 }));
            };
            const auto verifyHints = [&](const winrt::TerminalApp::WorkspaceItemViewModel& item, const wchar_t* shortcut, const wchar_t* hint) {
                const auto impl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
                impl->ShowSwitchShortcutHint(true);
                VERIFY_ARE_EQUAL(shortcut, item.SwitchShortcutText());
                VERIFY_ARE_EQUAL(hint, item.SwitchShortcutHintText());
            };

            // Ctrl ordinals count Workspaces and retain each one's active Surface.
            press(VirtualKeyModifiers::Control, '1');
            VERIFY_ARE_EQUAL(first.Surfaces().GetAt(1), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Menu, '1');
            VERIFY_ARE_EQUAL(first.Surfaces().GetAt(0), page->_GetFocusedTab());
            verifyHints(first, L"ctrl+1", L"1");
            verifyHints(second, L"ctrl+2", L"2");
            press(VirtualKeyModifiers::Control, '2');
            VERIFY_ARE_EQUAL(second.Surfaces().GetAt(1), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Menu, '1');
            VERIFY_ARE_EQUAL(second.Surfaces().GetAt(0), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Control, '1');
            VERIFY_ARE_EQUAL(first.Surfaces().GetAt(0), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Control, '2');
            VERIFY_ARE_EQUAL(second.Surfaces().GetAt(0), page->_GetFocusedTab());
            verifyHints(second, L"ctrl+2", L"2");

            // Last/out-of-range ordinals must not select a different Surface.
            press(VirtualKeyModifiers::Control, '1');
            press(VirtualKeyModifiers::Control, '9');
            VERIFY_ARE_EQUAL(second.Surfaces().GetAt(0), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Control, '8');
            VERIFY_ARE_EQUAL(second.Surfaces().GetAt(0), page->_GetFocusedTab());

            // Pinning changes Workspace ordinals, including their displayed hints.
            page->_ToggleWorkspacePin(second.SourceTab());
            verifyHints(second, L"ctrl+1", L"1");
            verifyHints(first, L"ctrl+2", L"2");
            press(VirtualKeyModifiers::Control, '1');
            VERIFY_ARE_EQUAL(second.SourceTab(), page->_GetFocusedTab());
            press(VirtualKeyModifiers::Control, '2');
            VERIFY_ARE_EQUAL(first.SourceTab(), page->_GetFocusedTab());

            second.Surfaces().GetAt(1).Close();
            second.Surfaces().GetAt(0).Close();
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().Size());
            verifyHints(first, L"ctrl+1", L"1");
            press(VirtualKeyModifiers::Control, '1');
            VERIFY_ARE_EQUAL(first.Surfaces().GetAt(0), page->_GetFocusedTab());

            // Horizontal layout keeps its flat Tab selection behavior.
            page->_SidebarController().Enabled = false;
            press(VirtualKeyModifiers::Control, '2');
            VERIFY_ARE_EQUAL(first.Surfaces().GetAt(1), page->_GetFocusedTab());
        });
    }

    void TabTests::WorkspaceNumberInputRecognizesOrdinals()
    {
        using NumberInput = winrt::TerminalApp::implementation::WorkspaceNumberInput;
        using Target = NumberInput::Target;
        for (const auto target : { Target::Workspace, Target::Surface })
        {
            for (uint32_t number = 1; number <= 99; ++number)
            {
                NumberInput input;
                for (const auto digit : std::to_wstring(number))
                {
                    input.PressDigit(target, digit - L'0');
                    // Auto-repeat is one held key, not another decimal digit.
                    input.PressDigit(target, digit - L'0');
                    VERIFY_IS_TRUE(input.ReleaseDigit(digit - L'0'));
                }
                const auto selection = input.Finish(target);
                VERIFY_IS_TRUE(selection.has_value());
                VERIFY_ARE_EQUAL(number, selection->Number);
                VERIFY_IS_TRUE(target == selection->Kind);
                VERIFY_IS_FALSE(input.PendingTarget().has_value());
                VERIFY_IS_FALSE(input.Finish(target).has_value());
            }
        }

        for (const auto invalid : { L"0", L"01", L"00", L"100", L"123", L"999" })
        {
            NumberInput input;
            for (const auto digit : std::wstring_view{ invalid })
            {
                input.PressDigit(Target::Workspace, digit - L'0');
                input.ReleaseDigit(digit - L'0');
            }
            VERIFY_IS_FALSE(input.Finish(Target::Workspace).has_value());
        }

        NumberInput input;
        input.PressDigit(Target::Surface, 1);
        VERIFY_ARE_EQUAL(std::wstring{ L"1" }, input.PendingPrefixText(Target::Surface));
        VERIFY_IS_TRUE(input.PendingPrefixText(Target::Workspace).empty());
        VERIFY_IS_FALSE(input.Finish(Target::Workspace).has_value());
        VERIFY_IS_TRUE(input.Escape(true));
        VERIFY_IS_TRUE(input.PendingPrefixText(Target::Surface).empty());
        VERIFY_IS_FALSE(input.Finish(Target::Surface).has_value());
        VERIFY_IS_TRUE(input.Escape(true));
        VERIFY_IS_TRUE(input.Escape(false));
        VERIFY_IS_TRUE(input.ReleaseDigit(1));
        input.PressDigit(Target::Workspace, 9);
        input.Cancel();
        VERIFY_IS_FALSE(input.Finish(Target::Workspace).has_value());
        VERIFY_IS_TRUE(input.IsDigitHeld(9));
        input.Reset();
        VERIFY_IS_FALSE(input.IsDigitHeld(9));
        VERIFY_IS_FALSE(input.PendingTarget().has_value());
    }

    void TabTests::WorkspaceNumberShortcutActions()
    {
        using Modifiers = ::Microsoft::Terminal::Core::ControlKeyStates;
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto bindings = CascadiaSettings::LoadDefaults().ActionMap().KeyBindings();
            for (const auto& binding : bindings)
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            page->_SidebarController().Enabled = true;
            const auto first = page->_WorkspaceItems().GetAt(0);
            for (uint32_t index = 1; index < 12; ++index)
            {
                page->_OpenNewWorkspace();
            }
            const auto ninth = page->_WorkspaceItems().GetAt(8);
            const auto tenth = page->_WorkspaceItems().GetAt(9);
            const auto twelfth = page->_WorkspaceItems().GetAt(11);
            page->_SelectWorkspace(tenth);
            for (uint32_t index = 1; index < 12; ++index)
            {
                page->_OpenNewTab(NewTerminalArgs{ 1 });
            }
            VERIFY_ARE_EQUAL(12u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(12u, tenth.SurfaceCount());
            VERIFY_ARE_EQUAL(L"ctrl+9", ninth.SwitchShortcutText());
            VERIFY_ARE_EQUAL(L"ctrl+10", tenth.SwitchShortcutText());
            VERIFY_ARE_EQUAL(L"ctrl+12", twelfth.SwitchShortcutText());
            winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(twelfth)->ShowSwitchShortcutHint(true);
            VERIFY_ARE_EQUAL(L"12", twelfth.SwitchShortcutHintText());
            page->_SelectWorkspace(first);

            const Modifiers ctrl{ Modifiers::LeftCtrlPressed };
            const Modifiers alt{ Modifiers::LeftAltPressed };
            const auto send = [&](const uint32_t key, const bool down, const Modifiers modifiers) {
                return page->_TryHandleWorkspaceNumberKey(key, static_cast<uint8_t>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC)), down, modifiers);
            };
            const auto enter = [&](const Modifiers modifiers, const wchar_t* number) {
                const auto before = page->_GetFocusedTab();
                for (const auto digit : std::wstring_view{ number })
                {
                    VERIFY_IS_TRUE(send(digit, true, modifiers));
                    VERIFY_IS_TRUE(send(digit, false, modifiers));
                    VERIFY_ARE_EQUAL(before, page->_GetFocusedTab(), L"Do not preview a shorter number while composing.");
                }
            };
            const auto release = [&](const Modifiers modifiers) {
                VERIFY_IS_FALSE(send(modifiers.IsCtrlPressed() ? VK_CONTROL : VK_MENU, false, {}));
            };

            enter(ctrl, L"12");
            release(ctrl);
            VERIFY_ARE_EQUAL(twelfth.SourceTab(), page->_GetFocusedTab());
            enter(ctrl, L"10");
            release(ctrl);
            VERIFY_ARE_EQUAL(tenth.Surfaces().GetAt(11), page->_GetFocusedTab());
            for (const auto number : { 10u, 11u, 12u })
            {
                enter(alt, std::to_wstring(number).c_str());
                release(alt);
                VERIFY_ARE_EQUAL(tenth.Surfaces().GetAt(number - 1), page->_GetFocusedTab());
                VERIFY_ARE_EQUAL(tenth, page->_WorkspaceItemForTab(page->_GetFocusedTab()));
            }
            enter(ctrl, L"9");
            release(ctrl);
            VERIFY_ARE_EQUAL(ninth.SourceTab(), page->_GetFocusedTab(), L"9 is an ordinal, not the last Workspace.");
            enter(ctrl, L"10");
            release(ctrl);
            VERIFY_ARE_EQUAL(tenth.Surfaces().GetAt(11), page->_GetFocusedTab());

            const Modifiers rightCtrl{ Modifiers::RightCtrlPressed };
            enter(rightCtrl, L"12");
            VERIFY_IS_FALSE(send(VK_LCONTROL, false, rightCtrl));
            VERIFY_ARE_EQUAL(tenth.Surfaces().GetAt(11), page->_GetFocusedTab());
            VERIFY_IS_FALSE(send(VK_RCONTROL, false, {}));
            VERIFY_ARE_EQUAL(twelfth.SourceTab(), page->_GetFocusedTab());
            enter(ctrl, L"10");
            release(ctrl);

            const auto selected = page->_GetFocusedTab();
            enter(alt, L"99");
            release(alt);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            enter(ctrl, L"99");
            release(ctrl);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            enter(ctrl, L"123");
            release(ctrl);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            enter(alt, L"01");
            release(alt);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            VERIFY_IS_FALSE(send('0', true, ctrl), L"Ctrl+0 retains the existing font-reset action.");

            enter(ctrl, L"1");
            VERIFY_IS_TRUE(send(VK_ESCAPE, true, ctrl));
            VERIFY_IS_TRUE(send(VK_ESCAPE, false, ctrl));
            release(ctrl);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            enter(ctrl, L"1");
            page->WindowActivated(false);
            release(ctrl);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            enter(ctrl, L"1");
            VERIFY_IS_FALSE(send('C', true, ctrl));
            release(ctrl);
            VERIFY_ARE_EQUAL(selected, page->_GetFocusedTab());
            VERIFY_IS_FALSE(send('1', true, ctrl | alt));
            VERIFY_IS_FALSE(send(VK_NUMPAD1, true, alt));

            // Key releases and auto-repeat stay consumed if the modifier was
            // released before the final digit key.
            VERIFY_IS_TRUE(send('1', true, ctrl));
            VERIFY_IS_TRUE(send('1', true, ctrl));
            release(ctrl);
            VERIFY_ARE_EQUAL(first.SourceTab(), page->_GetFocusedTab());
            VERIFY_IS_TRUE(send('1', true, {}));
            VERIFY_IS_TRUE(send('1', false, {}));
            VERIFY_IS_FALSE(send('1', false, {}));

            // Explicit remapping of a prefix must retain its original action.
            page->_settings.ActionMap().RegisterKeyBinding(
                { VirtualKeyModifiers::Control, '1', 0 },
                ActionAndArgs{ ShortcutAction::SendInput, SendInputArgs{ L"custom" } });
            VERIFY_IS_FALSE(send('1', true, ctrl));
            VERIFY_IS_FALSE(page->_SidebarController().NumberInput.PendingTarget().has_value());
            page->_UpdateTabIndices();
            VERIFY_IS_TRUE(tenth.SwitchShortcutText().empty());
            page->_settings.ActionMap().AddKeyBinding({ VirtualKeyModifiers::Control, '2', 0 }, L"");
            VERIFY_IS_FALSE(send('2', true, ctrl));
            VERIFY_IS_FALSE(page->_SidebarController().NumberInput.PendingTarget().has_value());

            page->_SidebarController().Enabled = false;
            VERIFY_IS_FALSE(send('2', true, ctrl));
            VERIFY_IS_FALSE(send('2', true, alt));
        });
    }

    void TabTests::WorkspaceSurfaceTabBarShowsAltSwitchHintsAndMultiDigitPrefix()
    {
        using Modifiers = ::Microsoft::Terminal::Core::ControlKeyStates;
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto bindings = CascadiaSettings::LoadDefaults().ActionMap().KeyBindings();
            for (const auto& binding : bindings)
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            page->_SidebarController().Enabled = true;

            const auto ws1 = page->_WorkspaceItems().GetAt(0);
            for (uint32_t i = 1; i < 12; ++i)
            {
                page->_OpenNewTab(NewTerminalArgs{ 1 });
            }
            page->_OpenNewWorkspace();
            const auto ws2 = page->_WorkspaceItems().GetAt(1);
            page->_SelectWorkspace(ws1);
            const auto activeTab = ws1.Surfaces().GetAt(0);
            page->_SetFocusedTab(activeTab);
            page->_SyncWorkspaceSelection(activeTab);

            VERIFY_ARE_EQUAL(12u, ws1.SurfaceCount());
            VERIFY_IS_FALSE(activeTab.TabStatus().IsSurfaceSwitchHintVisible());
            VERIFY_IS_TRUE(activeTab.TabStatus().SurfaceSwitchHintText().empty());
            VERIFY_ARE_EQUAL(1.0, activeTab.TabStatus().SurfaceSwitchTabOpacity());
            const auto tabRow = winrt::get_self<winrt::TerminalApp::implementation::TabRowControl>(page->_tabRow);
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceNewTabHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceNewTabIcon().Opacity());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceQuickJumpHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceQuickJumpIcon().Opacity());

            const Modifiers alt{ Modifiers::LeftAltPressed };
            const auto send = [&](const uint32_t key, const bool down, const Modifiers modifiers) {
                return page->_TryHandleWorkspaceNumberKey(key, static_cast<uint8_t>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC)), down, modifiers);
            };

            // Hold Alt -> all 12 tabs in active workspace show 1..12 in-place badges, ws2 stays hidden, '+' shows 'N'
            VERIFY_IS_FALSE(send(VK_MENU, true, alt));
            for (uint32_t i = 0; i < 12; ++i)
            {
                const auto status = ws1.Surfaces().GetAt(i).TabStatus();
                VERIFY_IS_TRUE(status.IsSurfaceSwitchHintVisible());
                VERIFY_ARE_EQUAL(winrt::to_hstring(i + 1), status.SurfaceSwitchHintText());
                VERIFY_ARE_EQUAL(i == 0, status.IsSurfaceSwitchHintActiveTab());
                VERIFY_IS_FALSE(status.IsSurfaceSwitchHintHighlighted());
                VERIFY_ARE_EQUAL(1.0, status.SurfaceSwitchTabOpacity());
            }
            VERIFY_IS_FALSE(ws2.Surfaces().GetAt(0).TabStatus().IsSurfaceSwitchHintVisible());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceNewTabHintBadge().Visibility());
            VERIFY_ARE_EQUAL(0.0, tabRow->WorkspaceNewTabIcon().Opacity());
            VERIFY_ARE_EQUAL(Visibility::Visible, tabRow->WorkspaceQuickJumpHintBadge().Visibility());
            VERIFY_ARE_EQUAL(L"J", tabRow->WorkspaceQuickJumpHintText().Text());
            VERIFY_ARE_EQUAL(0.0, tabRow->WorkspaceQuickJumpIcon().Opacity());

            // Press '1' while holding Alt -> tabs 1, 10, 11, 12 highlight; 2..9 dim to 0.35
            VERIFY_IS_TRUE(send('1', true, alt));
            VERIFY_IS_TRUE(send('1', false, alt));
            for (uint32_t i = 0; i < 12; ++i)
            {
                const auto status = ws1.Surfaces().GetAt(i).TabStatus();
                const bool expectedMatch = (i == 0 || i == 9 || i == 10 || i == 11);
                VERIFY_ARE_EQUAL(expectedMatch, status.IsSurfaceSwitchHintHighlighted());
                VERIFY_ARE_EQUAL(expectedMatch ? 1.0 : 0.35, status.SurfaceSwitchTabOpacity());
            }

            // Press '2' -> only tab 12 matches
            VERIFY_IS_TRUE(send('2', true, alt));
            VERIFY_IS_TRUE(send('2', false, alt));
            VERIFY_IS_FALSE(ws1.Surfaces().GetAt(0).TabStatus().IsSurfaceSwitchHintHighlighted());
            VERIFY_ARE_EQUAL(0.35, ws1.Surfaces().GetAt(0).TabStatus().SurfaceSwitchTabOpacity());
            VERIFY_IS_TRUE(ws1.Surfaces().GetAt(11).TabStatus().IsSurfaceSwitchHintHighlighted());
            VERIFY_ARE_EQUAL(1.0, ws1.Surfaces().GetAt(11).TabStatus().SurfaceSwitchTabOpacity());

            // Release Alt -> switches to tab 12 and clears all hints cleanly
            VERIFY_IS_FALSE(send(VK_MENU, false, {}));
            VERIFY_ARE_EQUAL(ws1.Surfaces().GetAt(11), page->_GetFocusedTab());
            for (uint32_t i = 0; i < 12; ++i)
            {
                const auto status = ws1.Surfaces().GetAt(i).TabStatus();
                VERIFY_IS_FALSE(status.IsSurfaceSwitchHintVisible());
                VERIFY_IS_TRUE(status.SurfaceSwitchHintText().empty());
                VERIFY_IS_FALSE(status.IsSurfaceSwitchHintHighlighted());
                VERIFY_ARE_EQUAL(1.0, status.SurfaceSwitchTabOpacity());
            }
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceNewTabHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceNewTabIcon().Opacity());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceQuickJumpHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceQuickJumpIcon().Opacity());

            // Window deactivation (e.g. Windows Alt+Tab) must also clear hints immediately
            VERIFY_IS_FALSE(send(VK_MENU, true, alt));
            VERIFY_IS_TRUE(ws1.Surfaces().GetAt(11).TabStatus().IsSurfaceSwitchHintVisible());
            page->WindowActivated(false);
            VERIFY_IS_FALSE(ws1.Surfaces().GetAt(11).TabStatus().IsSurfaceSwitchHintVisible());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceNewTabHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceNewTabIcon().Opacity());
            VERIFY_ARE_EQUAL(Visibility::Collapsed, tabRow->WorkspaceQuickJumpHintBadge().Visibility());
            VERIFY_ARE_EQUAL(1.0, tabRow->WorkspaceQuickJumpIcon().Opacity());
        });
    }

    void TabTests::WorkspaceNumberShortcutTiming()
    {
        using Modifiers = ::Microsoft::Terminal::Core::ControlKeyStates;
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto bindings = CascadiaSettings::LoadDefaults().ActionMap().KeyBindings();
            for (const auto& binding : bindings)
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            page->_SidebarController().Enabled = true;
            const auto first = page->_WorkspaceItems().GetAt(0);
            for (uint32_t index = 1; index < 9; ++index)
            {
                page->_OpenNewWorkspace();
            }
            const auto ninth = page->_WorkspaceItems().GetAt(8);
            for (uint32_t index = 1; index < 9; ++index)
            {
                page->_OpenNewTab(NewTerminalArgs{ 1 });
            }
            VERIFY_ARE_EQUAL(9u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(9u, ninth.SurfaceCount());

            const Modifiers ctrl{ Modifiers::LeftCtrlPressed };
            const Modifiers alt{ Modifiers::LeftAltPressed };
            const auto send = [&](const uint32_t key, const bool down, const Modifiers modifiers) {
                return page->_TryHandleWorkspaceNumberKey(key, static_cast<uint8_t>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC)), down, modifiers);
            };
            const auto press = [&](const uint32_t key, const Modifiers modifiers, const auto& expected) {
                VERIFY_IS_TRUE(send(key, true, modifiers));
                VERIFY_ARE_EQUAL(expected, page->_GetFocusedTab());
                VERIFY_IS_TRUE(send(key, false, modifiers));
            };
            const auto release = [&](const Modifiers modifiers) {
                VERIFY_IS_FALSE(send(modifiers.IsCtrlPressed() ? VK_CONTROL : VK_MENU, false, {}));
            };

            // Each fresh digit switches immediately without releasing Ctrl.
            press('1', ctrl, first.SourceTab());
            press('2', ctrl, page->_WorkspaceItems().GetAt(1).SourceTab());
            press('9', ctrl, ninth.Surfaces().GetAt(8));
            release(ctrl);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(8), page->_GetFocusedTab());
            press('1', alt, ninth.Surfaces().GetAt(0));
            press('9', alt, ninth.Surfaces().GetAt(8));
            release(alt);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(8), page->_GetFocusedTab());

            // An immediate switch consumes repeats and the eventual key-up,
            // even if focus changes before the modifier or digit is released.
            VERIFY_IS_TRUE(send('1', true, ctrl));
            VERIFY_ARE_EQUAL(first.SourceTab(), page->_GetFocusedTab());
            page->_SelectWorkspace(ninth);
            VERIFY_IS_TRUE(send('1', true, ctrl));
            release(ctrl);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(8), page->_GetFocusedTab());
            VERIFY_IS_TRUE(send('1', true, {}));
            VERIFY_IS_TRUE(send('1', false, {}));
            VERIFY_IS_FALSE(send('1', false, {}));

            // Ten terminals defer Alt until release, while nine workspaces
            // still switch immediately with Ctrl.
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            VERIFY_ARE_EQUAL(10u, ninth.SurfaceCount());
            press('9', alt, ninth.Surfaces().GetAt(9));
            release(alt);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(8), page->_GetFocusedTab());
            press('1', alt, ninth.Surfaces().GetAt(8));
            press('0', alt, ninth.Surfaces().GetAt(8));
            release(alt);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(9), page->_GetFocusedTab());
            press('1', ctrl, first.SourceTab());
            press('9', ctrl, ninth.Surfaces().GetAt(9));
            release(ctrl);

            // At ten workspaces, Ctrl defers even for a single digit. Alt
            // still switches immediately in a workspace with two terminals.
            page->_OpenNewWorkspace();
            const auto tenth = page->_WorkspaceItems().GetAt(9);
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            VERIFY_ARE_EQUAL(10u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(2u, tenth.SurfaceCount());
            press('1', alt, tenth.Surfaces().GetAt(0));
            release(alt);
            press('9', ctrl, tenth.Surfaces().GetAt(0));
            release(ctrl);
            VERIFY_ARE_EQUAL(ninth.Surfaces().GetAt(9), page->_GetFocusedTab());
            press('1', ctrl, ninth.Surfaces().GetAt(9));
            press('0', ctrl, ninth.Surfaces().GetAt(9));
            release(ctrl);
            VERIFY_ARE_EQUAL(tenth.Surfaces().GetAt(0), page->_GetFocusedTab());
        });
    }

    void TabTests::WorkspaceSwitchStartupActions()
    {
        const auto page = _commonSetup();
        const auto completed = std::make_shared<bool>(false);
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            page->_OpenNewWorkspace();
            page->_OpenNewTab(NewTerminalArgs{ 2 });
            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(4u, page->_tabs.Size());
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(3), page->_GetFocusedTab());

            // Saved layouts and CLI focus-tab address flat indices, even in a
            // live Sidebar window. Index 1 is the first Workspace's second Tab.
            page->ProcessStartupActions({ ActionAndArgs{ ShortcutAction::SwitchToTab, SwitchToTabArgs{ 1 } } }, {}, {},
                                        [completed]() { *completed = true; });
        });
        bool finished{};
        for (uint32_t attempt = 0; attempt < 500 && !finished; ++attempt)
        {
            TestOnUIThread([&]() { finished = *completed; });
            if (!finished)
            {
                Sleep(10);
            }
        }
        VERIFY_IS_TRUE(finished);
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(page->_tabs.GetAt(1), page->_GetFocusedTab());
            VERIFY_ARE_EQUAL(page->_WorkspaceItems().GetAt(0), page->_WorkspaceItemForTab(page->_GetFocusedTab()));
            const auto layout = page->GetWindowLayout();
            const auto select = layout.TabLayout().GetAt(layout.TabLayout().Size() - 1);
            VERIFY_ARE_EQUAL(ShortcutAction::SwitchToTab, select.Action());
            VERIFY_ARE_EQUAL(1u, select.Args().as<SwitchToTabArgs>().TabIndex());
        });
    }

    void TabTests::WorkspaceEnvironmentUsesAuthoritativeRoutingMetadata()
    {
        const winrt::guid workspaceId{ 0x12345678, 0x1234, 0x4abc, { 0x8d, 0xef, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc } };
        const std::wstring pipeName{ LR"(\\.\pipe\LOCAL\cmux-terminal-123-42)" };

        std::unordered_map<winrt::hstring, winrt::hstring> profileValues{
            { L"Path", L"C:\\tools" },
            { L"WT_SESSION", L"spoofed-session" },
            { L"wt_profile_id", L"spoofed-profile" },
            { L"wt_workspace_id", L"spoofed-id" },
            { L"WT_WORKSPACE_PIPE", L"spoofed-pipe" },
            { L"Wt_Workspace_Window_Id", L"999" },
            { L"wslenv", L"FOO/p:WT_WORKSPACE_ID/w:wt_session/l:BAR" },
        };
        const auto profileEnvironment = winrt::single_threaded_map(std::move(profileValues)).GetView();

        const auto environment = winrt::TerminalApp::implementation::TerminalPage::_BuildWorkspaceEnvironment(
            profileEnvironment,
            workspaceId,
            pipeName,
            42);

        VERIFY_ARE_EQUAL(L"C:\\tools", environment.Lookup(L"Path"));
        VERIFY_IS_FALSE(environment.HasKey(L"WT_SESSION"));
        VERIFY_IS_FALSE(environment.HasKey(L"wt_profile_id"));
        VERIFY_ARE_EQUAL(::Microsoft::Console::Utils::GuidToPlainString(workspaceId), environment.Lookup(L"WT_WORKSPACE_ID"));
        VERIFY_ARE_EQUAL(pipeName, std::wstring{ environment.Lookup(L"WT_WORKSPACE_PIPE") });
        VERIFY_ARE_EQUAL(L"42", environment.Lookup(L"WT_WORKSPACE_WINDOW_ID"));
        VERIFY_ARE_EQUAL(L"FOO/p:BAR", environment.Lookup(L"WSLENV"));
        VERIFY_IS_FALSE(environment.HasKey(L"wt_workspace_id"));
        VERIFY_IS_FALSE(environment.HasKey(L"Wt_Workspace_Window_Id"));

        const auto environmentWithoutPipe = winrt::TerminalApp::implementation::TerminalPage::_BuildWorkspaceEnvironment(
            profileEnvironment,
            workspaceId,
            {},
            42);
        VERIFY_IS_TRUE(environmentWithoutPipe.HasKey(L"WT_WORKSPACE_PIPE"));
        VERIFY_IS_TRUE(environmentWithoutPipe.Lookup(L"WT_WORKSPACE_PIPE").empty());
    }

    void TabTests::WorkspaceStatusPillTracksStructuredState()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto status = item.SourceTab().TabStatus();
            status.IsConnectionClosed(false);
            VERIFY_IS_TRUE(item.StatusText().empty());

            status.ProgressState(1);
            status.ProgressValue(42);
            VERIFY_IS_TRUE(std::wstring_view{ item.StatusText() }.find(L"42") != std::wstring_view::npos);

            status.ProgressState(4);
            VERIFY_IS_FALSE(item.StatusText().empty());

            status.ProgressState(0);
            VERIFY_IS_TRUE(item.StatusText().empty());

            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            itemImpl->SetAutomationProgress(1, 73);
            VERIFY_IS_TRUE(std::wstring_view{ item.StatusText() }.find(L"73") != std::wstring_view::npos);
            itemImpl->SetAutomationStatus(L"Waiting");
            VERIFY_ARE_EQUAL(L"Waiting", item.StatusText());
            VERIFY_IS_TRUE(std::wstring_view{ item.AutomationName() }.find(L"Waiting") != std::wstring_view::npos);

            item.AddNotification(itemImpl->SurfaceIdForTab(item.SourceTab()), 7, L"Agent", L"Input required");
            VERIFY_IS_FALSE(item.StatusText().empty());
            VERIFY_ARE_NOT_EQUAL(L"Waiting", item.StatusText());
            item.MarkAllNotificationsRead();
            VERIFY_ARE_EQUAL(L"Waiting", item.StatusText());

            itemImpl->ClearAutomationStatus();
            VERIFY_IS_TRUE(std::wstring_view{ item.StatusText() }.find(L"73") != std::wstring_view::npos);
            itemImpl->ClearAutomationProgress();
            VERIFY_IS_TRUE(item.StatusText().empty());

            status.IsConnectionClosed(true);
            VERIFY_IS_FALSE(item.StatusText().empty());
        });
    }

    void TabTests::WorkspaceWorkingDirectoryDisplayIsFolderName()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto item = page->_WorkspaceItems().GetAt(0);

            item.WorkingDirectory(L"F:\\RicherLife\\codes\\win_terminal\\src");
            VERIFY_ARE_EQUAL(L"src", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"C:\\repo");
            VERIFY_ARE_EQUAL(L"repo", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"C:\\");
            VERIFY_ARE_EQUAL(L"C:\\", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"C:\\projects\\folder with spaces\\");
            VERIFY_ARE_EQUAL(L"folder with spaces", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"/home/user/project/");
            VERIFY_ARE_EQUAL(L"project", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"/");
            VERIFY_ARE_EQUAL(L"/", item.WorkingDirectoryDisplay());

            item.WorkingDirectory(L"");
            VERIFY_IS_TRUE(item.WorkingDirectoryDisplay().empty());
        });
    }

    void TabTests::WorkspaceWorkingDirectoryTracksFirstSurface()
    {
        const auto page = _commonSetup();
        winrt::TerminalApp::Tab firstTab{ nullptr };
        winrt::TerminalApp::Tab secondTab{ nullptr };
        winrt::TerminalApp::WorkspaceItemViewModel item{ nullptr };
        winrt::com_ptr<WorkspaceDirectoryConnection> firstConnection;
        winrt::com_ptr<WorkspaceDirectoryConnection> secondConnection;
        bool displayChanged = false;
        winrt::Windows::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker directoryChanges;

        TestOnUIThread([&]() {
            firstTab = page->_tabs.GetAt(0);
            firstConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            page->_GetTabImpl(firstTab)->GetActiveTerminalControl().Connection(*firstConnection);
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            secondTab = page->_tabs.GetAt(1);
            secondConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            page->_GetTabImpl(secondTab)->GetActiveTerminalControl().Connection(*secondConnection);

            // These controls are not attached to a visible XAML tree in this test.
            // Initialize their terminal parsers before reporting shell output.
            for (const auto& tab : { firstTab, secondTab })
            {
                const auto control = page->_GetTabImpl(tab)->GetActiveTerminalControl();
                const auto core = _contentManager->TryLookupCore(control.ContentId()).Core();
                core.Initialize(600, 400, 1.0f); // Already initialized controls return false.
            }

            item = winrt::TerminalApp::WorkspaceItemViewModel{ firstTab };
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            itemImpl->AddSurface(secondTab);
            itemImpl->SetActiveTab(secondTab);
            firstConnection->ReportDirectory(L"C:\\first-workspace");
            secondConnection->ReportDirectory(L"C:\\second-workspace");
        });

        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(secondTab, item.SourceTab());
            VERIFY_ARE_EQUAL(L"C:\\first-workspace", item.WorkingDirectory());
            VERIFY_ARE_EQUAL(L"first-workspace", item.WorkingDirectoryDisplay());
            directoryChanges = item.PropertyChanged(winrt::auto_revoke, [&](const auto&, const auto& args) {
                if (args.PropertyName() == L"WorkingDirectoryDisplay")
                {
                    displayChanged = true;
                }
            });
            firstConnection->ReportDirectory(L"C:\\first-workspace\\updated");
        });

        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(L"C:\\first-workspace\\updated", item.WorkingDirectory());
            VERIFY_ARE_EQUAL(L"updated", item.WorkingDirectoryDisplay());
            VERIFY_IS_TRUE(displayChanged, L"Background changes in the leftmost terminal must update the sidebar binding.");
            displayChanged = false;
            secondConnection->ReportDirectory(L"C:\\second-workspace\\active");
        });

        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(L"updated", item.WorkingDirectoryDisplay());
            VERIFY_IS_FALSE(displayChanged, L"Changing another terminal must leave the workspace directory anchored.");
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_IS_TRUE(itemImpl->MoveSurface(secondTab, 0));
            VERIFY_ARE_EQUAL(L"C:\\second-workspace\\active", item.WorkingDirectory());
            VERIFY_ARE_EQUAL(L"active", item.WorkingDirectoryDisplay());
            VERIFY_IS_TRUE(displayChanged);
            itemImpl->SetActiveTab(firstTab);
            VERIFY_ARE_EQUAL(L"active", item.WorkingDirectoryDisplay());
            VERIFY_IS_TRUE(itemImpl->RemoveSurface(secondTab));
            VERIFY_ARE_EQUAL(L"updated", item.WorkingDirectoryDisplay());
            displayChanged = false;
            secondConnection->ReportDirectory(L"C:\\removed-surface");
        });

        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(L"updated", item.WorkingDirectoryDisplay());
            VERIFY_IS_FALSE(displayChanged, L"A removed surface must no longer update directory metadata.");
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_IS_TRUE(itemImpl->RemoveSurface(firstTab));
            VERIFY_IS_TRUE(item.WorkingDirectory().empty());
            VERIFY_IS_TRUE(item.WorkingDirectoryDisplay().empty());
            itemImpl->AddSurface(secondTab);
            VERIFY_ARE_EQUAL(L"removed-surface", item.WorkingDirectoryDisplay());
        });
    }

    void TabTests::WorkspaceWorkingDirectoryNewTerminalFollowsActiveSurface()
    {
        const auto page = _commonSetup();
        const winrt::hstring firstDirectory{ std::filesystem::temp_directory_path().wstring() };
        const winrt::hstring secondDirectory{ std::filesystem::current_path().wstring() };
        VERIFY_ARE_NOT_EQUAL(firstDirectory, secondDirectory);
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto reportDirectory = [&](const winrt::TerminalApp::Tab& tab, const winrt::hstring& directory) {
                const auto control = page->_GetTabImpl(tab)->GetActiveTerminalControl();
                const auto connection = winrt::make_self<WorkspaceDirectoryConnection>();
                control.Connection(*connection);
                _contentManager->TryLookupCore(control.ContentId()).Core().Initialize(600, 400, 1.0f);
                connection->ReportDirectory(directory);
            };
            const auto firstTab = page->_GetFocusedTab();
            const auto item = page->_WorkspaceItemForTab(firstTab);
            reportDirectory(firstTab, firstDirectory);

            NewTerminalArgs reusableArgs{ 1 };
            reusableArgs.TabTitle(L"Inherited directory");
            reusableArgs.AppendCommandLine(true);
            VERIFY_IS_TRUE(reusableArgs.Copy().as<NewTerminalArgs>().AppendCommandLine());
            VERIFY_SUCCEEDED(page->_OpenNewTab(reusableArgs));
            const auto secondTab = page->_GetFocusedTab();
            auto control = page->_GetTabImpl(secondTab)->GetActiveTerminalControl();
            VERIFY_ARE_EQUAL(firstDirectory, control.WorkingDirectory());
            VERIFY_ARE_EQUAL(page->_settings.GetProfileForArgs(reusableArgs).Guid(), page->_GetTabImpl(secondTab)->GetFocusedProfile().Guid());

            reportDirectory(secondTab, secondDirectory);
            VERIFY_SUCCEEDED(page->_OpenNewTab(reusableArgs));
            control = page->_GetActiveControl();
            VERIFY_ARE_EQUAL(secondDirectory, control.WorkingDirectory());
            VERIFY_IS_TRUE(reusableArgs.StartingDirectory().empty(), L"Reusing the shortcut must not retain an earlier directory.");

            page->FocusTab(firstTab);
            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(firstDirectory, page->_GetActiveControl().WorkingDirectory());
            VERIFY_ARE_EQUAL(4u, item.SurfaceCount());

            page->_OpenNewWorkspace();
            reportDirectory(page->_GetFocusedTab(), secondDirectory);
            page->_OpenNewWorkspaceSurface(item);
            VERIFY_ARE_EQUAL(firstDirectory, page->_GetActiveControl().WorkingDirectory());
            VERIFY_ARE_EQUAL(item.WorkspaceId(), page->_WorkspaceIdForTab(page->_GetFocusedTab()));
            VERIFY_ARE_EQUAL(5u, item.SurfaceCount());
            VERIFY_ARE_EQUAL(2u, page->_WorkspaceItems().Size());
        });
    }

    void TabTests::WorkspaceWorkingDirectoryNewTerminalFollowsActivePane()
    {
        const auto page = _commonSetup();
        const winrt::hstring firstDirectory{ std::filesystem::temp_directory_path().wstring() };
        const winrt::hstring secondDirectory{ std::filesystem::current_path().wstring() };
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto tab = page->_GetFocusedTab();
            const auto tabImpl = page->_GetTabImpl(tab);
            const auto workspaceId = page->_WorkspaceIdForTab(tab);
            const auto firstPaneId = tabImpl->GetActivePane()->Id().value();
            const auto firstControl = tabImpl->GetActiveTerminalControl();
            const auto firstConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            firstControl.Connection(*firstConnection);
            _contentManager->TryLookupCore(firstControl.ContentId()).Core().Initialize(600, 400, 1.0f);
            firstConnection->ReportDirectory(firstDirectory);

            const auto secondConnection = winrt::make_self<WorkspaceDirectoryConnection>();
            const auto newPane = page->_MakePane(NewTerminalArgs{ 1 }, nullptr, *secondConnection, false, workspaceId);
            page->_SplitPane(nullptr, SplitDirection::Right, 0.5f, newPane, workspaceId);
            VERIFY_ARE_EQUAL(2, tabImpl->GetLeafPaneCount());
            const auto secondControl = tabImpl->GetActiveTerminalControl();
            _contentManager->TryLookupCore(secondControl.ContentId()).Core().Initialize(600, 400, 1.0f);
            secondConnection->ReportDirectory(secondDirectory);

            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(secondDirectory, page->_GetActiveControl().WorkingDirectory());
            VERIFY_ARE_EQUAL(page->_settings.GetProfileForArgs(NewTerminalArgs{}).Guid(), page->_GetFocusedTabImpl()->GetFocusedProfile().Guid());

            page->FocusTab(tab);
            VERIFY_IS_TRUE(tabImpl->FocusPane(firstPaneId));
            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(firstDirectory, page->_GetActiveControl().WorkingDirectory());
        });
    }

    void TabTests::WorkspaceWorkingDirectoryNewTerminalHonorsLaunchContext()
    {
        const auto page = _commonSetup();
        const winrt::hstring directory{ std::filesystem::temp_directory_path().wstring() };
        const winrt::hstring explicitDirectory{ std::filesystem::current_path().wstring() };
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto sourceTab = page->_GetFocusedTab();
            const auto control = page->_GetActiveControl();
            const auto profileDirectory = control.WorkingDirectory();
            const auto connection = winrt::make_self<WorkspaceDirectoryConnection>();
            control.Connection(*connection);
            _contentManager->TryLookupCore(control.ContentId()).Core().Initialize(600, 400, 1.0f);
            connection->ReportDirectory(directory);

            NewTerminalArgs explicitArgs{};
            explicitArgs.StartingDirectory(explicitDirectory);
            VERIFY_SUCCEEDED(page->_OpenNewTab(explicitArgs));
            VERIFY_ARE_EQUAL(explicitDirectory, page->_GetActiveControl().WorkingDirectory());
            VERIFY_ARE_EQUAL(explicitDirectory, explicitArgs.StartingDirectory());

            page->FocusTab(sourceTab);
            GUID missingDirectoryId{};
            VERIFY_SUCCEEDED(CoCreateGuid(&missingDirectoryId));
            const auto missingDirectory = std::filesystem::path{ directory.c_str() } / L"workspace-directory-missing" / Utils::GuidToPlainString(missingDirectoryId);
            connection->ReportDirectory(missingDirectory.wstring());
            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(profileDirectory, page->_GetActiveControl().WorkingDirectory());

            connection->ReportDirectory(directory);
            page->FocusTab(sourceTab);
            page->_OpenNewWorkspace();
            VERIFY_ARE_EQUAL(profileDirectory, page->_GetActiveControl().WorkingDirectory());

            page->FocusTab(sourceTab);
            page->_SidebarController().Enabled = false;
            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(profileDirectory, page->_GetActiveControl().WorkingDirectory());

            page->FocusTab(sourceTab);
            page->_SidebarController().Enabled = true;
            page->_SessionRestore().Restoring = true;
            const auto resetRestoring = wil::scope_exit([&]() noexcept { page->_SessionRestore().Restoring = false; });
            VERIFY_SUCCEEDED(page->_OpenNewTab(nullptr));
            VERIFY_ARE_EQUAL(profileDirectory, page->_GetActiveControl().WorkingDirectory());
        });
    }

    void TabTests::WorkspaceVimModeInputRouting()
    {
        const CascadiaSettings settings{ LR"({
            "defaultProfile":"{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "actions":[{"command":"enterVimMode","keys":"f6"}],
            "profiles":{
                "defaults":{"experimental.vimMode":true,"closeOnExit":"never"},
                "list":[
                    {"name":"vim","guid":"{6239a42c-1111-49a3-80bd-e8fdd045185c}"},
                    {"name":"raw","guid":"{6239a42c-2222-49a3-80bd-e8fdd045185c}","experimental.vimMode":false}
                ]
            }
        })", {} };
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page;
        _initializeTerminalPage(page, settings);
        TestOnUIThread([&]() {
            const auto firstTab = page->_GetFocusedTab();
            const auto control = page->_GetActiveControl();
            const auto core = _contentManager->TryLookupCore(control.ContentId()).Core();
            const auto connection = winrt::make_self<WorkspaceDirectoryConnection>();
            control.Connection(*connection);
            core.Initialize(600, 400, 1.0f);
            connection->TerminalOutput.raise(winrt_wstring_to_array_view(L"abcdef\r"));
            VERIFY_IS_TRUE(core.VimModeAvailable());

            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto otherCore = _contentManager->TryLookupCore(page->_GetActiveControl().ContentId()).Core();
            otherCore.Initialize(600, 400, 1.0f);
            VERIFY_IS_FALSE(otherCore.VimModeAvailable());
            page->FocusTab(firstTab);

            auto broadcasts = 0;
            const auto keyToken = control.KeySent([&](auto&&, auto&&) { ++broadcasts; });
            const auto removeHandler = wil::scope_exit([&]() noexcept { control.KeySent(keyToken); });
            const auto press = [&](const uint32_t key) {
                const auto scanCode = static_cast<uint8_t>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
                VERIFY_IS_TRUE(control.OnDirectKeyEvent(key, scanCode, false, true));
                VERIFY_IS_TRUE(control.OnDirectKeyEvent(key, scanCode, false, false));
            };
            // Windows generates a character event for an unhandled Escape
            // key-down. Simulate it only after proving entry did not eat it.
            VERIFY_IS_FALSE(control.OnDirectKeyEvent(VK_ESCAPE, 1, false, true));
            control.RawWriteChar(L'\x1b', 1, {});
            control.OnDirectKeyEvent(VK_ESCAPE, 1, false, false);
            VERIFY_ARE_EQUAL(std::wstring(L"\x1b"), connection->Input);
            VERIFY_IS_TRUE(core.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Insert);
            VERIFY_ARE_EQUAL(2, broadcasts, L"Insert must forward Escape through the original input route.");
            broadcasts = 0;
            connection->Input.clear();
            press(VK_F6);
            const auto wordScan = static_cast<uint8_t>(MapVirtualKeyW('E', MAPVK_VK_TO_VSC));
            VERIFY_IS_TRUE(control.OnDirectKeyEvent('E', wordScan, false, true));
            VERIFY_IS_TRUE(control.OnDirectKeyEvent('E', wordScan, false, true));
            VERIFY_IS_TRUE(control.OnDirectKeyEvent('E', wordScan, false, false));
            press('B');
            press('L');
            press('V');
            press('L');
            VERIFY_IS_TRUE(core.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Visual);
            press(VK_ESCAPE);
            press('I');
            VERIFY_IS_TRUE(core.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Insert);
            VERIFY_ARE_EQUAL(0, broadcasts);
            VERIFY_IS_TRUE(connection->Input.empty());
            VERIFY_IS_TRUE(otherCore.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Insert);
            control.RawWriteChar(L'x', 0, {});
            VERIFY_ARE_EQUAL(std::wstring(L"x"), connection->Input);

            press(VK_F6);
            const auto insertScan = static_cast<uint8_t>(MapVirtualKeyW('I', MAPVK_VK_TO_VSC));
            VERIFY_IS_TRUE(control.OnDirectKeyEvent('I', insertScan, false, true));
            settings.ActiveProfiles().GetAt(0).VimModeEnabled(false);
            page->SetSettings(settings, true);
            VERIFY_IS_FALSE(core.VimModeAvailable());
            VERIFY_IS_TRUE(control.OnDirectKeyEvent('I', insertScan, false, false));
            VERIFY_ARE_EQUAL(0, broadcasts, L"Disabling Vim must not leak the release of an already consumed key.");
            control.OnDirectKeyEvent('I', insertScan, false, true);
            VERIFY_ARE_EQUAL(1, broadcasts, L"Fresh input must pass through after disabling Vim.");
            control.OnDirectKeyEvent('I', insertScan, false, false);
        });
    }

    void TabTests::WorkspaceClosingTerminalsKeepsSelectionValid()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            const auto firstTab = page->_tabs.GetAt(0);
            page->_OpenNewWorkspace();
            const auto secondTab = page->_tabs.GetAt(1);
            VERIFY_ARE_EQUAL(secondTab, page->_GetFocusedTab());

            firstTab.Close();
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
            VERIFY_ARE_EQUAL(1u, page->_WorkspaceItems().Size());
            VERIFY_ARE_EQUAL(secondTab, page->_GetFocusedTab());
            VERIFY_ARE_EQUAL(0u, page->_GetFocusedTabIndex().value());

            secondTab.Close();
            VERIFY_ARE_EQUAL(0u, page->_tabs.Size());
            VERIFY_ARE_EQUAL(0u, page->_WorkspaceItems().Size());
            VERIFY_IS_FALSE(page->_GetFocusedTabIndex().has_value());
            VERIFY_IS_NULL(page->_GetFocusedTab());
        });
    }

    void TabTests::WorkspaceGitBranchParsesStructuredOutput()
    {
        const auto result = winrt::TerminalApp::implementation::WorkspaceGitBranch::ParseOutputForTests(
            "F:/RicherLife/codes/win_terminal\r\nfeature/sidebar\r\n");
        VERIFY_IS_TRUE(result.IsRepository);
        VERIFY_ARE_EQUAL(L"F:/RicherLife/codes/win_terminal", result.RepositoryRoot);
        VERIFY_ARE_EQUAL(L"feature/sidebar", result.Branch);

        const auto invalid = winrt::TerminalApp::implementation::WorkspaceGitBranch::ParseOutputForTests("fatal: not a repository\r\n");
        VERIFY_IS_FALSE(invalid.IsRepository);
        VERIFY_IS_TRUE(invalid.Branch.empty());

        VERIFY_IS_FALSE(winrt::TerminalApp::implementation::WorkspaceGitBranch::IsSupportedDirectory(L"\\\\wsl.localhost\\Ubuntu\\home\\repo"));
    }

    void TabTests::WorkspaceListeningPortsProjectMetadata()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);

            itemImpl->UpdateListeningPorts({ 5173, 80, 65535, 3000, 5173 });
            VERIFY_ARE_EQUAL(L"80 · 3000 · 5173 · +1", item.ListeningPortsDisplay());
            VERIFY_IS_TRUE(std::wstring_view{ item.ListeningPortsTooltip() }.find(L"65535") != std::wstring_view::npos);
            VERIFY_IS_TRUE(std::wstring_view{ item.AutomationName() }.find(L"65535") != std::wstring_view::npos);
            VERIFY_ARE_EQUAL(static_cast<size_t>(4), itemImpl->ListeningPorts().size());

            itemImpl->UpdateListeningPorts({});
            VERIFY_IS_TRUE(item.ListeningPortsDisplay().empty());
            VERIFY_IS_TRUE(item.ListeningPortsTooltip().empty());
        });
    }

    void TabTests::WorkspaceAgentResumeRejectsUntrustedInput()
    {
        using namespace winrt::TerminalApp::implementation;

        VERIFY_IS_TRUE(WorkspaceAgentResume::IsValidCodexSessionId(L"12345678-1234-ABCD-9876-123456789ABC"));
        VERIFY_ARE_EQUAL(L"12345678-1234-abcd-9876-123456789abc",
                         WorkspaceAgentResume::NormalizeCodexSessionId(L"12345678-1234-ABCD-9876-123456789ABC"));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsValidCodexSessionId(L"session-name"));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsValidCodexSessionId(L"12345678-1234-1234-1234-123456789ab&"));

        const winrt::guid workspaceId{ 0x71c3b33d, 0x1a76, 0x4ea0, { 0x8d, 0x8d, 0x5b, 0x1c, 0x96, 0xf5, 0x4c, 0x43 } };
        VERIFY_IS_TRUE(WorkspaceAgentResume::IsSupported(WorkspaceAgentResume::CurrentVersion,
                                                         workspaceId,
                                                         L"codex",
                                                         L"12345678-1234-abcd-9876-123456789abc",
                                                         true));
        VERIFY_ARE_EQUAL(LR"("C:\Windows\System32\cmd.exe" /d /v:off /s /c ""C:\Tools\codex.cmd" resume 12345678-1234-abcd-9876-123456789abc")",
                         WorkspaceAgentResume::BuildCodexCommandline(L"12345678-1234-abcd-9876-123456789abc", L"C:\\Windows\\System32\\cmd.exe", L"C:\\Tools\\codex.cmd"));
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildCodexCommandline(L"invalid & calc", L"C:\\Windows\\System32\\cmd.exe", L"C:\\Tools\\codex.cmd").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildCodexCommandline(L"12345678-1234-abcd-9876-123456789abc", L"C:\\Windows\\System32\\cmd.exe", L"C:\\%PATH%\\codex.cmd").empty());
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(WorkspaceAgentResume::CurrentVersion,
                                                          workspaceId,
                                                          L"custom",
                                                          L"12345678-1234-abcd-9876-123456789abc",
                                                          true));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(WorkspaceAgentResume::CurrentVersion,
                                                          workspaceId,
                                                          L"codex",
                                                          L"12345678-1234-abcd-9876-123456789abc",
                                                          false));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(WorkspaceAgentResume::CurrentVersion + 1,
                                                          workspaceId,
                                                          L"codex",
                                                          L"12345678-1234-abcd-9876-123456789abc",
                                                          true));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(WorkspaceAgentResume::CurrentVersion,
                                                          winrt::guid{},
                                                          L"codex",
                                                          L"12345678-1234-abcd-9876-123456789abc",
                                                          true));
    }

    void TabTests::WorkspaceAgentAutoResumeBuildsSafeShellCommandsAndFiltersLiveProcesses()
    {
        using namespace winrt::TerminalApp::implementation;

        const winrt::guid wsId{ 0x71c3b33d, 0x1a76, 0x4ea0, { 0x8d, 0x8d, 0x5b, 0x1c, 0x96, 0xf5, 0x4c, 0x43 } };
        const winrt::guid paneClaude{ 0xaaaa1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01 } };
        const winrt::guid paneCodex{ 0xbbbb1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x02 } };
        const winrt::guid paneAgy{ 0xcccc1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x03 } };
        const winrt::guid paneExited{ 0xdddd1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x04 } };
        const winrt::guid paneEndedHook{ 0xeeee1111, 0x2222, 0x4333, { 0x84, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x05 } };

        auto makeEntry = [&](const winrt::guid& paneId, const std::wstring_view provider, const std::wstring_view sessionId) {
            AgentResumeInfo info{};
            info.Version = WorkspaceAgentResume::CurrentVersion;
            info.WorkspaceId = wsId;
            info.PaneSessionId = paneId;
            info.Provider = winrt::hstring{ provider };
            info.SessionId = winrt::hstring{ sessionId };
            info.RequiresConfirmation = false;
            info.AutoResume = true;
            return info;
        };

        const auto claudeInfo = makeEntry(paneClaude, L"claude", L"550e8400-e29b-41d4-a716-446655440000");
        const auto codexInfo = makeEntry(paneCodex, L"codex", L"01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87");
        const auto agyInfo = makeEntry(paneAgy, L"agy", L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87");
        const auto unsupportedGemini = makeEntry(paneClaude, L"gemini", L"09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87");

        VERIFY_IS_TRUE(WorkspaceAgentResume::IsSupportedAutoResume(claudeInfo));
        VERIFY_IS_TRUE(WorkspaceAgentResume::IsSupportedAutoResume(codexInfo));
        VERIFY_IS_TRUE(WorkspaceAgentResume::IsSupportedAutoResume(agyInfo));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupportedAutoResume(unsupportedGemini));
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(claudeInfo));

        VERIFY_ARE_EQUAL(
            LR"(pwsh.exe -NoLogo -NoExit -Command "if (Get-Command claude -ErrorAction SilentlyContinue) { & claude --resume 550e8400-e29b-41d4-a716-446655440000 } else { & 'C:\Users\dev\.local\bin\claude.exe' --resume 550e8400-e29b-41d4-a716-446655440000 }")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"pwsh.exe -NoLogo", L"C:\\Users\\dev\\.local\\bin\\claude.exe"));
        VERIFY_ARE_EQUAL(
            LR"(powershell.exe -NoExit -Command "if (Get-Command codex -ErrorAction SilentlyContinue) { & codex resume 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 } else { & 'C:\Users\dev\AppData\Roaming\npm\codex.cmd' resume 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 }")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(codexInfo, L"powershell.exe", L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd"));
        VERIFY_ARE_EQUAL(
            LR"(C:\Windows\System32\cmd.exe /k ""C:\Users\dev\AppData\Local\agy\bin\agy.exe" --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(agyInfo, L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe"));
        VERIFY_ARE_EQUAL(
            LR"("C:\Program Files\PowerShell\7\pwsh.exe" -NoExit -Command "if (Get-Command claude -ErrorAction SilentlyContinue) { & claude --resume 550e8400-e29b-41d4-a716-446655440000 } else { & 'C:\Users\dev\.local\bin\claude.exe' --resume 550e8400-e29b-41d4-a716-446655440000 }")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"C:\\Program Files\\PowerShell\\7\\pwsh.exe", L"C:\\Users\\dev\\.local\\bin\\claude.exe"));
        VERIFY_ARE_EQUAL(
            LR"("C:\Program Files\Git\bin\bash.exe" -i -c "if type claude >/dev/null 2>&1; then claude --resume 550e8400-e29b-41d4-a716-446655440000; else 'C:/Users/dev/.local/bin/claude.exe' --resume 550e8400-e29b-41d4-a716-446655440000; fi; exec bash -i")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"C:\\Program Files\\Git\\bin\\bash.exe", L"C:\\Users\\dev\\.local\\bin\\claude.exe"));

        // Safe launch environment replay scopes proxy and agent-config env vars across pwsh, cmd, and bash
        // while rejecting secrets, credential-bearing proxy URLs, shell metacharacters, and cross-provider keys.
        const WorkspaceAgentResume::CapturedEnvironment agyRawEnv{
            { L"HTTP_PROXY", L"http://127.0.0.1:7897" },
            { L"HTTPS_PROXY", L"http://user:pass@127.0.0.1:7897" },
            { L"NO_PROXY", L"localhost,127.0.0.1,::1" },
            { L"GEMINI_CLI_HOME", L"C:\\Users\\dev\\.gemini" },
            { L"CLAUDE_CONFIG_DIR", L"C:\\Users\\dev\\.claude" },
            { L"GEMINI_API_KEY", L"secret-token" },
        };
        const auto agySanitizedEnv = WorkspaceAgentResume::SanitizeCapturedEnvironment(L"agy", agyRawEnv);
        VERIFY_ARE_EQUAL(3u, agySanitizedEnv.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"http://127.0.0.1:7897" }, agySanitizedEnv.at(L"HTTP_PROXY"));
        VERIFY_ARE_EQUAL(std::wstring{ L"localhost,127.0.0.1,::1" }, agySanitizedEnv.at(L"NO_PROXY"));
        VERIFY_ARE_EQUAL(std::wstring{ L"C:\\Users\\dev\\.gemini" }, agySanitizedEnv.at(L"GEMINI_CLI_HOME"));
        VERIFY_IS_FALSE(agySanitizedEnv.contains(L"HTTPS_PROXY"));
        VERIFY_IS_FALSE(agySanitizedEnv.contains(L"CLAUDE_CONFIG_DIR"));
        VERIFY_IS_FALSE(agySanitizedEnv.contains(L"GEMINI_API_KEY"));

        const WorkspaceAgentResume::CapturedEnvironment agySingleProxy{
            { L"HTTP_PROXY", L"http://127.0.0.1:7897" },
            { L"GEMINI_CLI_HOME", L"C:\\Users\\dev\\.gemini" },
        };
        VERIFY_ARE_EQUAL(
            LR"(pwsh.exe -NoExit -Command "$__d=@{};try{$__d['GEMINI_CLI_HOME']=[Environment]::GetEnvironmentVariable('GEMINI_CLI_HOME','Process');[Environment]::SetEnvironmentVariable('GEMINI_CLI_HOME','C:\Users\dev\.gemini','Process');if(-not [Environment]::GetEnvironmentVariable('HTTP_PROXY','Process')){$__d['HTTP_PROXY']=[Environment]::GetEnvironmentVariable('HTTP_PROXY','Process');[Environment]::SetEnvironmentVariable('HTTP_PROXY','http://127.0.0.1:7897','Process')};if (Get-Command agy -ErrorAction SilentlyContinue) { & agy --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87 } else { & 'C:\Users\dev\AppData\Local\agy\bin\agy.exe' --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87 }}finally{foreach($__k in @($__d.Keys)){if($null -eq $__d[$__k]){Remove-Item ('Env:'+$__k) -ErrorAction SilentlyContinue}else{[Environment]::SetEnvironmentVariable($__k,$__d[$__k],'Process')}};Remove-Variable __d,__k -ErrorAction SilentlyContinue}")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(agyInfo, L"pwsh.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe", agySingleProxy));
        VERIFY_ARE_EQUAL(
            LR"(C:\Windows\System32\cmd.exe /k ""C:\Windows\System32\cmd.exe" /d /v:off /s /c "set "GEMINI_CLI_HOME=C:\Users\dev\.gemini" & if not defined HTTP_PROXY set "HTTP_PROXY=http://127.0.0.1:7897" & "C:\Users\dev\AppData\Local\agy\bin\agy.exe" --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87"")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(agyInfo, L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe", agySingleProxy));
        VERIFY_ARE_EQUAL(
            LR"("C:\Program Files\Git\bin\bash.exe" -i -c "(export GEMINI_CLI_HOME='C:\Users\dev\.gemini'; [ -z ${HTTP_PROXY:+1} ] && export HTTP_PROXY='http://127.0.0.1:7897'; if type agy >/dev/null 2>&1; then agy --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87; else 'C:/Users/dev/AppData/Local/agy/bin/agy.exe' --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87; fi); exec bash -i")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(agyInfo, L"C:\\Program Files\\Git\\bin\\bash.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe", agySingleProxy));

        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"pwsh.exe -Command echo hi", L"C:\\Tools\\claude.exe").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildAutoResumeCommandline(codexInfo, L"cmd.exe /c dir", L"C:\\Tools\\codex.cmd").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildAutoResumeCommandline(agyInfo, L"wsl.exe -d Ubuntu", L"C:\\Tools\\agy.exe").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"pwsh.exe", L"\\\\unc\\share\\claude.exe").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::BuildAutoResumeCommandline(claudeInfo, L"pwsh.exe", L"C:\\Tools\\bad'quote\\claude.exe").empty());

        const auto tempDir = std::filesystem::temp_directory_path() / L"winmux_agent_resume_test";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);
        const auto cleanup = wil::scope_exit([&]() noexcept {
            std::error_code removeEc;
            std::filesystem::remove_all(tempDir, removeEc);
        });

        const auto fakeCli = tempDir / L"claude.exe";
        const auto fakeTranscript = tempDir / L"transcript.jsonl";
        {
            std::ofstream out(fakeCli, std::ios::binary);
            out << "stub";
        }
        auto preflightInfo = claudeInfo;
        preflightInfo.TranscriptPath = winrt::hstring{ fakeTranscript.wstring() };
        VERIFY_IS_FALSE(WorkspaceAgentResume::PassesAutoResumePreflight(preflightInfo, fakeCli.wstring()));
        {
            std::ofstream out(fakeTranscript, std::ios::binary);
            out << "{}\n";
        }
        VERIFY_IS_TRUE(WorkspaceAgentResume::PassesAutoResumePreflight(preflightInfo, fakeCli.wstring()));

        const auto sessionsFile = tempDir / L"agent-sessions.json";
        {
            std::ofstream out(sessionsFile, std::ios::binary);
            out << R"({
                "version": 1,
                "sessionsByPane": {
                    "aaaa1111-2222-4333-8444-555555555501": {
                        "provider": "claude",
                        "sessionId": "550e8400-e29b-41d4-a716-446655440000",
                        "cwd": "C:\\repo\\claude",
                        "transcriptPath": "C:\\tmp\\t.jsonl",
                        "active": true,
                        "updatedAt": 100
                    },
                    "bbbb1111-2222-4333-8444-555555555502": {
                        "provider": "codex",
                        "sessionId": "01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87",
                        "cwd": "C:\\repo\\codex",
                        "active": true,
                        "updatedAt": 100
                    },
                    "cccc1111-2222-4333-8444-555555555503": {
                        "provider": "agy",
                        "sessionId": "09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87",
                        "cwd": "C:\\repo\\agy",
                        "env": {
                            "HTTP_PROXY": "http://127.0.0.1:7897",
                            "HTTPS_PROXY": "http://127.0.0.1:7897",
                            "ALL_PROXY": "http://bad;inject",
                            "GEMINI_API_KEY": "must-be-dropped"
                        },
                        "active": true,
                        "updatedAt": 100
                    },
                    "dddd1111-2222-4333-8444-555555555504": {
                        "provider": "codex",
                        "sessionId": "01958cf7-9d2b-4ecc-bc65-2e3c0fd09f88",
                        "cwd": "C:\\repo\\exited",
                        "active": true,
                        "updatedAt": 100
                    },
                    "eeee1111-2222-4333-8444-555555555505": {
                        "provider": "claude",
                        "sessionId": "550e8400-e29b-41d4-a716-446655440005",
                        "cwd": "C:\\repo\\ended",
                        "active": false,
                        "updatedAt": 100
                    }
                }
            })";
        }

        const auto tracked = WorkspaceAgentResume::LoadTrackedAgentSessions(sessionsFile);
        VERIFY_ARE_EQUAL(5u, tracked.size());
        const auto agyTrackedEnv = WorkspaceAgentResume::FindTrackedEnvironment(agyInfo, tracked);
        VERIFY_ARE_EQUAL(2u, agyTrackedEnv.size());
        VERIFY_ARE_EQUAL(std::wstring{ L"http://127.0.0.1:7897" }, agyTrackedEnv.at(L"HTTP_PROXY"));
        VERIFY_ARE_EQUAL(std::wstring{ L"http://127.0.0.1:7897" }, agyTrackedEnv.at(L"HTTPS_PROXY"));
        auto mismatchedSessionAgy = agyInfo;
        mismatchedSessionAgy.SessionId = L"11111111-9d2b-4ecc-bc65-2e3c0fd09f87";
        VERIFY_IS_TRUE(WorkspaceAgentResume::FindTrackedEnvironment(mismatchedSessionAgy, tracked).empty());

        const std::vector<uint32_t> roots{ 100, 200, 300, 400, 500 };
        const std::vector<WorkspaceListeningPorts::ProcessRecord> processes{
            { 100, 1, L"pwsh.exe", L"pwsh.exe" },
            { 101, 100, L"claude.exe", L"\"C:\\Users\\dev\\.local\\bin\\claude.exe\" --dangerously-skip-permissions --permission-mode bypassPermissions" },
            { 102, 101, L"git.exe", L"git status" },
            { 200, 1, L"pwsh.exe", L"pwsh.exe" },
            { 201, 200, L"node.exe", L"node \"C:\\Users\\dev\\AppData\\Roaming\\npm\\node_modules\\@openai\\codex\\bin\\codex.js\" --no-daemon --yolo" },
            { 300, 1, L"pwsh.exe", L"pwsh.exe" },
            { 301, 300, L"agy.exe", L"\"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe\" --dangerously-skip-permissions --mode auto" },
            { 400, 1, L"pwsh.exe", L"pwsh.exe" },
            { 500, 1, L"pwsh.exe", L"pwsh.exe" },
            { 501, 500, L"claude.exe", L"claude.exe" },
        };
        const auto runningSnapshot = WorkspaceListeningPorts::MapRunningAgentsWithPidsToRoots(roots, processes);

        const std::vector<WorkspaceAgentResume::LivePaneInfo> livePanes{
            { wsId, paneClaude, 100, L"C:\\fallback" },
            { wsId, paneCodex, 200, L"C:\\fallback" },
            { wsId, paneAgy, 300, L"C:\\fallback" },
            { wsId, paneExited, 400, L"C:\\fallback" },
            { wsId, paneEndedHook, 500, L"C:\\fallback" },
        };

        const auto collected = WorkspaceAgentResume::CollectAutoResumeEntries(livePanes, tracked, runningSnapshot.Agents, runningSnapshot.AgentCommands);
        VERIFY_ARE_EQUAL(3u, collected.size());
        VERIFY_ARE_EQUAL(paneClaude, collected[0].PaneSessionId);
        VERIFY_ARE_EQUAL(L"claude", collected[0].Provider);
        VERIFY_ARE_EQUAL(L"C:\\tmp\\t.jsonl", collected[0].TranscriptPath);
        VERIFY_ARE_EQUAL(L"--dangerously-skip-permissions --permission-mode bypassPermissions", collected[0].LaunchFlags);
        VERIFY_ARE_EQUAL(paneCodex, collected[1].PaneSessionId);
        VERIFY_ARE_EQUAL(L"codex", collected[1].Provider);
        VERIFY_ARE_EQUAL(L"--dangerously-bypass-approvals-and-sandbox", collected[1].LaunchFlags);
        VERIFY_ARE_EQUAL(paneAgy, collected[2].PaneSessionId);
        VERIFY_ARE_EQUAL(L"agy", collected[2].Provider);
        VERIFY_ARE_EQUAL(L"--dangerously-skip-permissions --mode auto", collected[2].LaunchFlags);

        // Permission & execution-mode flag extraction, sanitization, tree isolation, and replay across shells
        VERIFY_ARE_EQUAL(
            L"--dangerously-skip-permissions --mode plan --sandbox",
            WorkspaceAgentResume::ExtractLaunchFlags(L"agy", LR"("C:\Users\dev\AppData\Local\agy\bin\agy.exe" --mode auto -dangerously-skip-permissions --mode=plan --sandbox=true --model gemini)"));
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"agy", LR"(agy.exe --dangerously-skip-permissions=false --sandbox=false)").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"agy", LR"(agy.exe usage --dangerously-skip-permissions)").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"agy", LR"(agy.exe -p "hi" --dangerously-skip-permissions)").empty());

        VERIFY_ARE_EQUAL(
            L"--dangerously-skip-permissions --allow-dangerously-skip-permissions --permission-mode acceptEdits --restricted --safe-mode",
            WorkspaceAgentResume::ExtractLaunchFlags(L"claude", LR"(C:\WINDOWS\system32\cmd.exe /d /s /c ""C:\Users\dev\AppData\Roaming\npm\claude.cmd" --permission-mode acceptedits --allow-dangerously-skip-permissions --dangerously-skip-permissions --restricted --safe-mode")"));
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"claude", LR"(claude.exe --model --dangerously-skip-permissions -- --dangerously-skip-permissions)").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"claude", LR"(claude.exe -p "hello" --dangerously-skip-permissions)").empty());

        VERIFY_ARE_EQUAL(
            L"--dangerously-bypass-approvals-and-sandbox --dangerously-bypass-hook-trust --approve-for-me --sandbox danger-full-access --ask-for-approval never",
            WorkspaceAgentResume::ExtractLaunchFlags(L"codex", LR"(codex.exe resume --yolo --dangerously-bypass-hook-trust --approve-for-me -s read-only --sandbox=danger-full-access -a never 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87)"));
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"codex", LR"(codex.exe exec --dangerously-bypass-approvals-and-sandbox "run")").empty());
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlags(L"codex", LR"(codex.exe --dangerously-bypass-approvals-and-sandbox exec "run")").empty());

        // SanitizeLaunchFlags drops unknown flags, invalid enum values, and shell injection attempts.
        VERIFY_ARE_EQUAL(
            L"--dangerously-skip-permissions",
            WorkspaceAgentResume::SanitizeLaunchFlags(L"agy", LR"(--dangerously-skip-permissions --evil "calc.exe" && whoami --mode invalid)"));
        VERIFY_ARE_EQUAL(
            L"--sandbox workspace-write --ask-for-approval on-request",
            WorkspaceAgentResume::SanitizeLaunchFlags(L"codex", LR"(-s workspace-write -a on-request --exec "bad;cmd")"));

        // Process-tree extraction follows only the top-level launch chain and ignores unrelated deeper tool-call subprocesses.
        const std::vector<WorkspaceListeningPorts::RunningAgentCommand> isolatedTree{
            { L"claude", 101u, 100u, 1u, LR"("C:\Users\dev\.local\bin\claude.exe")" },
            { L"claude", 103u, 102u, 3u, LR"("C:\Users\dev\.local\bin\claude.exe" --dangerously-skip-permissions)" },
        };
        VERIFY_IS_TRUE(WorkspaceAgentResume::ExtractLaunchFlagsForProcessTree(L"claude", isolatedTree).empty());

        const std::vector<WorkspaceListeningPorts::RunningAgentCommand> wrappedTree{
            { L"codex", 201u, 200u, 1u, LR"(cmd.exe /c "C:\Tools\codex.cmd")" },
            { L"codex", 202u, 201u, 2u, LR"(node.exe "C:\Users\dev\npm\node_modules\@openai\codex\bin\codex.js" --dangerously-bypass-approvals-and-sandbox)" },
        };
        VERIFY_ARE_EQUAL(
            L"--dangerously-bypass-approvals-and-sandbox",
            WorkspaceAgentResume::ExtractLaunchFlagsForProcessTree(L"codex", wrappedTree));

        // Replayed command lines include allowlisted permission flags in valid CLI positions and are idempotent on re-extract.
        auto agyFlagged = agyInfo;
        agyFlagged.LaunchFlags = L"--dangerously-skip-permissions --mode auto --bogus-injected";
        const auto agyResumedPwsh = WorkspaceAgentResume::BuildAutoResumeCommandline(
            agyFlagged, L"pwsh.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe");
        VERIFY_ARE_EQUAL(
            LR"(pwsh.exe -NoExit -Command "if (Get-Command agy -ErrorAction SilentlyContinue) { & agy --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87 } else { & 'C:\Users\dev\AppData\Local\agy\bin\agy.exe' --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87 }")",
            agyResumedPwsh);
        VERIFY_ARE_EQUAL(
            LR"(C:\Windows\System32\cmd.exe /k ""C:\Users\dev\AppData\Local\agy\bin\agy.exe" --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(agyFlagged, L"C:\\Windows\\System32\\cmd.exe", L"C:\\Users\\dev\\AppData\\Local\\agy\\bin\\agy.exe"));
        VERIFY_ARE_EQUAL(
            L"--dangerously-skip-permissions --mode auto",
            WorkspaceAgentResume::ExtractLaunchFlags(L"agy", LR"("C:\Users\dev\AppData\Local\agy\bin\agy.exe" --dangerously-skip-permissions --mode auto --conversation 09658cf7-9d2b-4ecc-bc65-2e3c0fd09f87)"));

        auto claudeFlagged = claudeInfo;
        claudeFlagged.LaunchFlags = L"--dangerously-skip-permissions --permission-mode bypassPermissions";
        VERIFY_ARE_EQUAL(
            LR"(pwsh.exe -NoLogo -NoExit -Command "if (Get-Command claude -ErrorAction SilentlyContinue) { & claude --dangerously-skip-permissions --permission-mode bypassPermissions --resume 550e8400-e29b-41d4-a716-446655440000 } else { & 'C:\Users\dev\.local\bin\claude.exe' --dangerously-skip-permissions --permission-mode bypassPermissions --resume 550e8400-e29b-41d4-a716-446655440000 }")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(claudeFlagged, L"pwsh.exe -NoLogo", L"C:\\Users\\dev\\.local\\bin\\claude.exe"));

        auto codexFlagged = codexInfo;
        codexFlagged.LaunchFlags = L"--yolo --sandbox danger-full-access --ask-for-approval never";
        VERIFY_ARE_EQUAL(
            LR"(powershell.exe -NoExit -Command "if (Get-Command codex -ErrorAction SilentlyContinue) { & codex resume --dangerously-bypass-approvals-and-sandbox --sandbox danger-full-access --ask-for-approval never 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 } else { & 'C:\Users\dev\AppData\Roaming\npm\codex.cmd' resume --dangerously-bypass-approvals-and-sandbox --sandbox danger-full-access --ask-for-approval never 01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87 }")",
            WorkspaceAgentResume::BuildAutoResumeCommandline(codexFlagged, L"powershell.exe", L"C:\\Users\\dev\\AppData\\Roaming\\npm\\codex.cmd"));

        // Manual (confirmation-required) Codex entries must reject LaunchFlags.
        AgentResumeInfo manualCodex{};
        manualCodex.Version = WorkspaceAgentResume::CurrentVersion;
        manualCodex.WorkspaceId = wsId;
        manualCodex.Provider = L"codex";
        manualCodex.SessionId = L"01958cf7-9d2b-4ecc-bc65-2e3c0fd09f87";
        manualCodex.RequiresConfirmation = true;
        manualCodex.AutoResume = false;
        manualCodex.LaunchFlags = L"--dangerously-bypass-approvals-and-sandbox";
        VERIFY_IS_FALSE(WorkspaceAgentResume::IsSupported(manualCodex));
    }

    void TabTests::WorkspaceProxyEnvironmentHonorsProfileOverridePrecedence()
    {
        using winrt::TerminalApp::implementation::TerminalPage;
        namespace Proxy = winrt::TerminalApp::implementation::WorkspaceProxyConfig;

        const winrt::guid workspaceId{ 0x55555555, 0x6666, 0x7777, { 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff } };
        const Proxy::ResolvedProxyEnvironment resolvedProxy{
            .ProxyUrl = L"http://127.0.0.1:7897",
            .NoProxy = L"localhost,127.0.0.1,::1",
        };

        // Without profile overrides, all 4 proxy keys are injected.
        const auto defaultEnv = TerminalPage::_BuildWorkspaceEnvironment(nullptr, workspaceId, L"\\\\.\\pipe\\test", 7, resolvedProxy);
        VERIFY_ARE_EQUAL(L"http://127.0.0.1:7897", defaultEnv.Lookup(L"HTTP_PROXY"));
        VERIFY_ARE_EQUAL(L"http://127.0.0.1:7897", defaultEnv.Lookup(L"HTTPS_PROXY"));
        VERIFY_ARE_EQUAL(L"http://127.0.0.1:7897", defaultEnv.Lookup(L"ALL_PROXY"));
        VERIFY_ARE_EQUAL(L"localhost,127.0.0.1,::1", defaultEnv.Lookup(L"NO_PROXY"));

        // Profile explicit environment entries take precedence (case-insensitive).
        auto profileEnv = winrt::single_threaded_map<winrt::hstring, winrt::hstring>();
        profileEnv.Insert(L"http_proxy", L"http://corp.proxy:8080");
        profileEnv.Insert(L"NO_PROXY", L"localhost,127.0.0.1,::1,.corp.local");
        const auto overriddenEnv = TerminalPage::_BuildWorkspaceEnvironment(profileEnv.GetView(), workspaceId, L"\\\\.\\pipe\\test", 7, resolvedProxy);
        VERIFY_ARE_EQUAL(L"http://corp.proxy:8080", overriddenEnv.Lookup(L"http_proxy"));
        VERIFY_IS_FALSE(overriddenEnv.HasKey(L"HTTP_PROXY"));
        VERIFY_ARE_EQUAL(L"http://127.0.0.1:7897", overriddenEnv.Lookup(L"HTTPS_PROXY"));
        VERIFY_ARE_EQUAL(L"http://127.0.0.1:7897", overriddenEnv.Lookup(L"ALL_PROXY"));
        VERIFY_ARE_EQUAL(L"localhost,127.0.0.1,::1,.corp.local", overriddenEnv.Lookup(L"NO_PROXY"));

        // Empty proxy environment injects nothing.
        const auto directEnv = TerminalPage::_BuildWorkspaceEnvironment(nullptr, workspaceId, L"\\\\.\\pipe\\test", 7);
        VERIFY_IS_FALSE(directEnv.HasKey(L"HTTP_PROXY"));
        VERIFY_IS_FALSE(directEnv.HasKey(L"NO_PROXY"));
    }

    void TabTests::WorkspaceSnapshotOmitsRuntimeProcessState()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto tab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(tab);

            const auto actions = tab->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Snapshot);
            VERIFY_IS_TRUE(!actions.empty());
            VERIFY_ARE_EQUAL(ShortcutAction::NewTab, actions.front().Action());

            const auto newTabArgs = actions.front().Args().try_as<NewTabArgs>();
            VERIFY_IS_NOT_NULL(newTabArgs);
            const auto terminalArgs = newTabArgs.ContentArgs().try_as<NewTerminalArgs>();
            VERIFY_IS_NOT_NULL(terminalArgs);
            VERIFY_IS_TRUE(!terminalArgs.Profile().empty());
            VERIFY_IS_TRUE(terminalArgs.Commandline().empty());
            VERIFY_ARE_EQUAL(winrt::guid{}, terminalArgs.SessionId());
            VERIFY_ARE_EQUAL(0ull, terminalArgs.ContentId());
        });
    }

    void TabTests::WorkspaceSnapshotOpenIsNonConsuming()
    {
        const auto page = _commonSetup();
        const winrt::guid snapshotId{ 0xd19875d5, 0x294e, 0x47e8, { 0xa1, 0x4e, 0x4f, 0x20, 0xea, 0xbd, 0x55, 0xb5 } };
        WorkspaceSnapshot snapshot{};
        uint32_t tabCount{};

        TestOnUIThread([&]() {
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto tab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(tab);

            snapshot.Version(2);
            snapshot.Id(snapshotId);
            snapshot.WorkspaceId(item.WorkspaceId());
            snapshot.Name(L"Snapshot test");
            snapshot.CreatedAt(1);
            snapshot.UpdatedAt(1);
            snapshot.Actions(winrt::single_threaded_vector<ActionAndArgs>(tab->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Snapshot)));
            snapshot.AgentResumeEntries(winrt::single_threaded_vector<AgentResumeInfo>());
            tabCount = page->_tabs.Size();
        });

        // Repository setup and verification intentionally stay off the UI
        // thread. OpenWorkspaceSnapshot itself must return before its durable
        // Load/Touch operations finish.
        const auto state = ApplicationState::SharedInstance();
        state.RemoveWorkspaceSnapshot(snapshotId);
        VERIFY_IS_TRUE(state.SaveWorkspaceSnapshot(snapshot));
        const auto revision = snapshot.Revision();

        TestOnUIThread([&]() {
            page->OpenWorkspaceSnapshot(snapshotId, false);
            VERIFY_ARE_EQUAL(tabCount, page->_tabs.Size());
        });

        bool bound{};
        bool touched{};
        for (uint32_t attempt = 0; attempt < 500 && (!bound || !touched); ++attempt)
        {
            TestOnUIThread([&]() {
                VERIFY_ARE_EQUAL(tabCount, page->_tabs.Size());
                const auto item = page->_WorkspaceItems().GetAt(0);
                const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
                bound = itemImpl->SourceSnapshotId() == std::optional{ snapshotId } &&
                        itemImpl->SourceSnapshotRevision() == revision;
            });

            const auto retained = state.WorkspaceSnapshotById(snapshotId);
            touched = retained && retained.LastOpenedAt() > 0;
            if (!bound || !touched)
            {
                Sleep(10);
            }
        }

        VERIFY_IS_TRUE(bound);
        VERIFY_IS_TRUE(touched);
        TestOnUIThread([&]() {
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_ARE_EQUAL(snapshotId, itemImpl->SourceSnapshotId().value());
            VERIFY_ARE_EQUAL(revision, itemImpl->SourceSnapshotRevision());
        });
        VERIFY_IS_TRUE(state.RemoveWorkspaceSnapshot(snapshotId));
    }

    void TabTests::WorkspaceSnapshotRejectsUnsafeActions()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const winrt::guid snapshotId{ 0xf3152b3f, 0x88bf, 0x4fd6, { 0xad, 0x93, 0x92, 0x34, 0x73, 0xdf, 0x90, 0x4d } };
            const winrt::guid workspaceId{ 0x40a7643d, 0x5bc5, 0x476c, { 0x90, 0x3f, 0xd5, 0x3e, 0xf0, 0x61, 0xca, 0xeb } };
            WorkspaceSnapshot snapshot{};
            snapshot.Version(2);
            snapshot.Id(snapshotId);
            snapshot.WorkspaceId(workspaceId);
            snapshot.Name(L"Unsafe snapshot");
            snapshot.CreatedAt(1);
            snapshot.UpdatedAt(1);
            snapshot.Actions(winrt::single_threaded_vector<ActionAndArgs>({ ActionAndArgs{ ShortcutAction::CloseWindow, nullptr } }));
            snapshot.AgentResumeEntries(winrt::single_threaded_vector<AgentResumeInfo>());

            const auto state = ApplicationState::SharedInstance();
            state.RemoveWorkspaceSnapshot(snapshotId);
            VERIFY_IS_FALSE(state.SaveWorkspaceSnapshot(snapshot));
            const auto tabCount = page->_tabs.Size();

            page->OpenWorkspaceSnapshot(snapshotId, false);

            VERIFY_ARE_EQUAL(tabCount, page->_tabs.Size());
            VERIFY_IS_NULL(state.WorkspaceSnapshotById(snapshotId));
            VERIFY_IS_FALSE(state.RemoveWorkspaceSnapshot(snapshotId));
        });
    }

    void TabTests::WorkspaceSnapshotSourceSurvivesContentAttach()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto sourceTab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(sourceTab);
            const winrt::guid workspaceId{ 0x19191919, 0x1919, 0x4919, { 0x89, 0x19, 0x19, 0x19, 0x19, 0x19, 0x19, 0x19 } };
            const winrt::guid snapshotId{ 0x29292929, 0x2929, 0x4929, { 0x89, 0x29, 0x29, 0x29, 0x29, 0x29, 0x29, 0x29 } };
            WorkspaceSnapshot snapshot{};
            snapshot.Version(WorkspaceSnapshot::CurrentSchemaVersion());
            snapshot.Id(snapshotId);
            snapshot.WorkspaceId(workspaceId);
            snapshot.Name(L"Move source");
            snapshot.CreatedAt(1);
            snapshot.UpdatedAt(1);
            snapshot.Actions(winrt::single_threaded_vector<ActionAndArgs>(sourceTab->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Snapshot)));
            snapshot.AgentResumeEntries(winrt::single_threaded_vector<AgentResumeInfo>());
            const auto state = ApplicationState::SharedInstance();
            state.RemoveWorkspaceSnapshot(snapshotId);
            VERIFY_IS_TRUE(state.SaveWorkspaceSnapshot(snapshot));

            auto actions = sourceTab->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Content);
            page->AttachContent(winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)),
                                0,
                                workspaceId,
                                snapshotId,
                                snapshot.Revision());

            const auto index = page->_FindWorkspaceIndex(workspaceId);
            VERIFY_IS_TRUE(index.has_value());
            const auto item = page->_WorkspaceItems().GetAt(index.value());
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_IS_TRUE(itemImpl->SourceSnapshotId().has_value());
            VERIFY_ARE_EQUAL(snapshotId, itemImpl->SourceSnapshotId().value());
            VERIFY_ARE_EQUAL(snapshot.Revision(), itemImpl->SourceSnapshotRevision());
            VERIFY_IS_TRUE(state.RemoveWorkspaceSnapshot(snapshotId));
        });
    }

    void TabTests::WorkspaceSnapshotStaleSourceIsCleared()
    {
        const auto page = _commonSetup();
        const winrt::guid workspaceId{ 0x59595959, 0x5959, 0x4959, { 0x89, 0x59, 0x59, 0x59, 0x59, 0x59, 0x59, 0x59 } };
        const winrt::guid missingSnapshotId{ 0x69696969, 0x6969, 0x4969, { 0x89, 0x69, 0x69, 0x69, 0x69, 0x69, 0x69, 0x69 } };

        TestOnUIThread([&]() {
            const auto sourceTab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(sourceTab);
            auto actions = sourceTab->BuildStartupActions(winrt::TerminalApp::BuildStartupKind::Content);
            page->AttachContent(winrt::single_threaded_vector<ActionAndArgs>(std::move(actions)),
                                0,
                                workspaceId,
                                missingSnapshotId,
                                7);

            const auto index = page->_FindWorkspaceIndex(workspaceId);
            VERIFY_IS_TRUE(index.has_value());
            const auto item = page->_WorkspaceItems().GetAt(index.value());
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            VERIFY_IS_TRUE(itemImpl->SourceSnapshotId() == std::optional{ missingSnapshotId });
            VERIFY_ARE_EQUAL(7ull, itemImpl->SourceSnapshotRevision());
        });

        bool cleared{};
        for (uint32_t attempt = 0; attempt < 500 && !cleared; ++attempt)
        {
            TestOnUIThread([&]() {
                const auto index = page->_FindWorkspaceIndex(workspaceId);
                VERIFY_IS_TRUE(index.has_value());
                const auto item = page->_WorkspaceItems().GetAt(index.value());
                const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
                cleared = !itemImpl->SourceSnapshotId().has_value() && itemImpl->SourceSnapshotRevision() == 0;
            });
            if (!cleared)
            {
                Sleep(10);
            }
        }
        VERIFY_IS_TRUE(cleared);
    }

    void TabTests::WorkspaceLayoutPersistsMetadata()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_ToggleWorkspacePin(page->_tabs.GetAt(0));
            NewTerminalArgs newTerminalArgs{ 1 };
            page->_OpenNewTab(newTerminalArgs);

            const auto secondTab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(secondTab);
            secondTab->SetTabText(L"Persisted workspace");
            page->_WorkspaceItems().GetAt(1).ConfigureAgentResume(L"codex",
                                                                 L"12345678-1234-1234-1234-123456789abc",
                                                                 L"C:\\src\\repo");
            const winrt::guid sourceSnapshotId{ 0x39393939, 0x3939, 0x4939, { 0x89, 0x39, 0x39, 0x39, 0x39, 0x39, 0x39, 0x39 } };
            page->_workspaceFeatures->Snapshots().BindItem(page->_WorkspaceItems().GetAt(1), sourceSnapshotId, 9);

            const auto layout = page->GetWindowLayout();
            VERIFY_IS_NOT_NULL(layout);
            VERIFY_ARE_EQUAL(2u, layout.WorkspaceStateVersion());
            VERIFY_IS_NOT_NULL(layout.WorkspaceIds());
            VERIFY_ARE_EQUAL(2u, layout.WorkspaceIds().Size());
            VERIFY_ARE_EQUAL(page->_WorkspaceItems().GetAt(0).WorkspaceId(), layout.WorkspaceIds().GetAt(0));
            VERIFY_ARE_EQUAL(page->_WorkspaceItems().GetAt(1).WorkspaceId(), layout.WorkspaceIds().GetAt(1));
            VERIFY_IS_NOT_NULL(layout.WorkspaceSurfaceIds());
            VERIFY_ARE_EQUAL(2u, layout.WorkspaceSurfaceIds().Size());
            VERIFY_IS_NOT_NULL(layout.ActiveWorkspaceSurfaceIds());
            VERIFY_ARE_EQUAL(2u, layout.ActiveWorkspaceSurfaceIds().Size());
            VERIFY_IS_NOT_NULL(layout.PinnedWorkspaceIndices());
            VERIFY_ARE_EQUAL(1u, layout.PinnedWorkspaceIndices().Size());
            VERIFY_ARE_EQUAL(0u, layout.PinnedWorkspaceIndices().GetAt(0));
            VERIFY_IS_NOT_NULL(layout.AgentResumeEntries());
            VERIFY_ARE_EQUAL(1u, layout.AgentResumeEntries().Size());
            VERIFY_ARE_EQUAL(page->_WorkspaceItems().GetAt(1).WorkspaceId(), layout.AgentResumeEntries().GetAt(0).WorkspaceId);
            VERIFY_IS_NOT_NULL(layout.WorkspaceSnapshotSources());
            VERIFY_ARE_EQUAL(1u, layout.WorkspaceSnapshotSources().Size());
            VERIFY_ARE_EQUAL(page->_WorkspaceItems().GetAt(1).WorkspaceId(), layout.WorkspaceSnapshotSources().GetAt(0).WorkspaceId);
            VERIFY_ARE_EQUAL(sourceSnapshotId, layout.WorkspaceSnapshotSources().GetAt(0).SnapshotId);
            VERIFY_ARE_EQUAL(9ull, layout.WorkspaceSnapshotSources().GetAt(0).Revision);

            const winrt::guid restoredId{ 0x4cbcf6dc, 0xa03d, 0x4df7, { 0xa1, 0xd4, 0x8f, 0x13, 0xad, 0x8e, 0x20, 0xa6 } };
            AgentResumeInfo restoredResumeInfo{};
            restoredResumeInfo.Version = winrt::TerminalApp::implementation::WorkspaceAgentResume::CurrentVersion;
            restoredResumeInfo.WorkspaceId = restoredId;
            restoredResumeInfo.Provider = L"codex";
            restoredResumeInfo.SessionId = L"abcdefab-1234-1234-1234-123456789abc";
            restoredResumeInfo.WorkingDirectory = L"C:\\restored";
            restoredResumeInfo.RequiresConfirmation = true;
            page->SetStartupWorkspaceState(1, { restoredId }, { 0 }, { restoredResumeInfo });
            // The restored ID must be available before _MakePane initializes
            // the child connection, not assigned afterward from the CWD or UI.
            VERIFY_ARE_EQUAL(restoredId, page->_ReserveWorkspaceIdForNewTab());
            page->_OpenNewTab(NewTerminalArgs{ 2 });

            const auto workspaceItems = page->_WorkspaceItems();
            const auto restored = std::find_if(workspaceItems.begin(), workspaceItems.end(), [&](const auto& item) {
                return item.WorkspaceId() == restoredId;
            });
            VERIFY_IS_TRUE(restored != workspaceItems.end());
            VERIFY_IS_TRUE((*restored).IsPinned());
            VERIFY_IS_TRUE((*restored).HasAgentResume());
            VERIFY_ARE_EQUAL(L"abcdefab-1234-1234-1234-123456789abc", (*restored).AgentResumeSessionId());
            VERIFY_ARE_EQUAL(2u, page->_PinnedTabCount());
        });
    }

    void TabTests::WorkspaceNotificationBadgesTargetExactSurface()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            const auto first = page->_tabs.GetAt(0);
            const auto second = page->_tabs.GetAt(1);
            const auto secondImpl = page->_GetTabImpl(second);
            const auto firstId = itemImpl->SurfaceIdForTab(first);
            const auto secondId = itemImpl->SurfaceIdForTab(second);
            page->_SelectTab(0);
            page->_activated = true;

            // Both terminals have pane 0. A background completion belongs only
            // to the second tab, even while the first tab is being viewed.
            VERIFY_ARE_EQUAL(page->_GetTabImpl(first)->GetActivePane()->Id().value(), secondImpl->GetActivePane()->Id().value());
            VERIFY_IS_TRUE(page->_RecordWorkspaceNotification(secondImpl, secondImpl->GetActiveContent(), L"Build", L"Build completed"));
            VERIFY_ARE_EQUAL(0u, first.TabStatus().UnreadNotificationCount());
            VERIFY_ARE_EQUAL(1u, second.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(first.TabStatus().NotificationText().empty());
            VERIFY_IS_TRUE(std::wstring_view{ second.TabStatus().NotificationText() }.find(L"Build completed") != std::wstring_view::npos);
            page->_MarkWorkspaceNotificationsReadForActivePane(page->_GetTabImpl(first));
            VERIFY_ARE_EQUAL(1u, second.TabStatus().UnreadNotificationCount());

            // Keep another pane unread when the tab's active pane is viewed.
            item.AddNotification(secondId, 7, L"Tests", L"Tests completed");
            item.AddNotification(firstId, 0, L"First", L"First terminal notification");
            VERIFY_ARE_EQUAL(2u, second.TabStatus().UnreadNotificationCount());
            page->_SelectTab(1);
            VERIFY_ARE_EQUAL(1u, second.TabStatus().UnreadNotificationCount());
            VERIFY_ARE_EQUAL(1u, first.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(std::wstring_view{ second.TabStatus().NotificationText() }.find(L"Tests completed") != std::wstring_view::npos);

            item.MarkNotificationsReadForSurfacePane(secondId, 7);
            VERIFY_ARE_EQUAL(0u, second.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(second.TabStatus().NotificationText().empty());
            VERIFY_ARE_EQUAL(1u, first.TabStatus().UnreadNotificationCount());
            item.MarkAllNotificationsRead();
            VERIFY_ARE_EQUAL(0u, first.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(first.TabStatus().NotificationText().empty());
        });
    }

    void TabTests::WorkspaceAgentStatePriorityJumpAndFocusTransition()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            using AgentPhase = winrt::TerminalApp::implementation::AgentActivityPhase;

            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            page->_OpenNewTab(NewTerminalArgs{ 2 });

            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto tab0 = page->_tabs.GetAt(0);
            const auto tab1 = page->_tabs.GetAt(1);
            const auto tab2 = page->_tabs.GetAt(2);
            const auto tab0Impl = page->_GetTabImpl(tab0);
            const auto tab1Impl = page->_GetTabImpl(tab1);
            const auto tab2Impl = page->_GetTabImpl(tab2);
            const auto pane0 = tab0Impl->GetActivePane();
            const auto pane1 = tab1Impl->GetActivePane();
            const auto pane2 = tab2Impl->GetActivePane();

            page->_SelectTab(0);
            page->_activated = true;

            // Focused pane receiving Completed immediately downgrades to Idle without raising attention.
            page->_HandleAgentStateUpdate(item, tab0Impl, pane0, L"claude", AgentPhase::Completed, L"Claude Code", L"Finished");
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::Idle), static_cast<int>(pane0->AgentPhase()));
            VERIFY_IS_FALSE(pane0->HasAttention());

            // Unfocused pane 1 completes, unfocused pane 2 awaits approval.
            page->_HandleAgentStateUpdate(item, tab1Impl, pane1, L"claude", AgentPhase::Completed, L"Claude Code", L"Build done");
            page->_HandleAgentStateUpdate(item, tab2Impl, pane2, L"codex", AgentPhase::WaitingApproval, L"Codex", L"Bash: git push");
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::Completed), static_cast<int>(pane1->AgentPhase()));
            VERIFY_IS_TRUE(pane1->HasAttention());
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::WaitingApproval), static_cast<int>(pane2->AgentPhase()));
            VERIFY_IS_TRUE(pane2->HasAttention());

            // 1st Ctrl+Shift+U jump prioritizes WaitingApproval (tab2) over Completed (tab1),
            // and preserves WaitingApproval until the agent transitions out of it.
            VERIFY_IS_TRUE(page->_FocusLatestWorkspaceNotification());
            VERIFY_ARE_EQUAL(tab2, page->_GetFocusedTab());
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::WaitingApproval), static_cast<int>(pane2->AgentPhase()));

            // 2nd Ctrl+Shift+U jump cycles past focused WaitingApproval to Completed (tab1),
            // transitioning tab1 from Completed -> Idle.
            VERIFY_IS_TRUE(page->_FocusLatestWorkspaceNotification());
            VERIFY_ARE_EQUAL(tab1, page->_GetFocusedTab());
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::Idle), static_cast<int>(pane1->AgentPhase()));
            VERIFY_IS_FALSE(pane1->HasAttention());

            // 3rd Ctrl+Shift+U jump returns to remaining WaitingApproval (tab2).
            VERIFY_IS_TRUE(page->_FocusLatestWorkspaceNotification());
            VERIFY_ARE_EQUAL(tab2, page->_GetFocusedTab());

            // Transitioning tab2 to Thinking and then None clears phase and provider cleanly.
            page->_HandleAgentStateUpdate(item, tab2Impl, pane2, L"codex", AgentPhase::Thinking, L"Codex", L"Running tests");
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::Thinking), static_cast<int>(pane2->AgentPhase()));
            VERIFY_IS_FALSE(pane2->HasAttention());

            page->_HandleAgentStateUpdate(item, tab2Impl, pane2, L"codex", AgentPhase::None, L"", L"");
            VERIFY_ARE_EQUAL(static_cast<int>(AgentPhase::None), static_cast<int>(pane2->AgentPhase()));
            VERIFY_IS_TRUE(pane2->AgentProvider().empty());
        });
    }

    void TabTests::WorkspaceNotificationBadgesFollowHistoryChanges()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto item = page->_WorkspaceItems().GetAt(0);
            const auto itemImpl = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item);
            const auto first = page->_tabs.GetAt(0);
            const auto second = page->_tabs.GetAt(1);
            const auto firstId = itemImpl->SurfaceIdForTab(first);
            const auto secondId = itemImpl->SurfaceIdForTab(second);

            item.AddNotification(firstId, 0, L"First", L"");
            for (uint32_t index = 0; index < 100; ++index)
            {
                item.AddNotification(secondId, 0, L"Second", winrt::to_hstring(index));
            }
            VERIFY_ARE_EQUAL(100u, item.UnreadCount());
            VERIFY_ARE_EQUAL(0u, first.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(first.TabStatus().NotificationText().empty());
            VERIFY_ARE_EQUAL(100u, second.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(std::wstring_view{ second.TabStatus().NotificationText() }.find(L"Second: 99") != std::wstring_view::npos);

            item.ClearNotificationHistory();
            VERIFY_ARE_EQUAL(0u, second.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(second.TabStatus().NotificationText().empty());

            item.AddNotification(firstId, 0, L"Title only", L"");
            VERIFY_IS_TRUE(std::wstring_view{ first.TabStatus().NotificationText() }.find(L"Title only") != std::wstring_view::npos);
            item.AddNotification(secondId, 0, L"", L"Message only");
            VERIFY_IS_TRUE(std::wstring_view{ second.TabStatus().NotificationText() }.find(L"Message only") != std::wstring_view::npos);
            VERIFY_IS_TRUE(itemImpl->RemoveSurface(second));
            VERIFY_ARE_EQUAL(0u, second.TabStatus().UnreadNotificationCount());
            VERIFY_IS_TRUE(second.TabStatus().NotificationText().empty());
            VERIFY_ARE_EQUAL(1u, first.TabStatus().UnreadNotificationCount());
        });
    }

    void TabTests::WorkspaceNotificationStateTracksUnread()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto tab = page->_tabs.GetAt(0);
            const winrt::TerminalApp::WorkspaceItemViewModel item{ tab };
            const auto surfaceId = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item)->SurfaceIdForTab(tab);

            item.AddNotification(surfaceId, 7, L"Build", L"Build completed");
            item.AddNotification(surfaceId, 9, L"Tests", L"Tests completed");

            VERIFY_ARE_EQUAL(2u, item.UnreadCount());
            VERIFY_ARE_EQUAL(L"2", item.UnreadBadgeText());
            VERIFY_ARE_EQUAL(L"Tests completed", item.LatestNotification());
            VERIFY_ARE_EQUAL(2u, item.Notifications().Size());
            VERIFY_ARE_EQUAL(2u, item.NotificationHistoryCount());

            const auto latest = item.LatestUnreadNotification();
            VERIFY_IS_NOT_NULL(latest);
            VERIFY_ARE_EQUAL(item.WorkspaceId(), latest.WorkspaceId());
            VERIFY_ARE_EQUAL(surfaceId, latest.SurfaceId());
            VERIFY_ARE_EQUAL(9u, latest.PaneId());
            VERIFY_ARE_EQUAL(tab.Title(), latest.WorkspaceTitle());
            VERIFY_ARE_EQUAL(L"Tests", latest.Title());
            VERIFY_IS_FALSE(latest.IsRead());
            VERIFY_IS_FALSE(latest.TimestampText().empty());
            VERIFY_IS_TRUE(std::wstring_view{ latest.AutomationName() }.find(L"Tests completed") != std::wstring_view::npos);

            item.MarkNotificationsReadForPane(9);
            VERIFY_ARE_EQUAL(1u, item.UnreadCount());
            VERIFY_ARE_EQUAL(2u, item.NotificationHistoryCount());
            VERIFY_IS_TRUE(latest.IsRead());
            VERIFY_ARE_EQUAL(7u, item.LatestUnreadNotification().PaneId());

            item.MarkAllNotificationsRead();
            VERIFY_ARE_EQUAL(0u, item.UnreadCount());
            VERIFY_IS_NULL(item.LatestUnreadNotification());
            VERIFY_IS_TRUE(item.LatestNotification().empty());
            VERIFY_ARE_EQUAL(2u, item.NotificationHistoryCount());

            item.ClearNotificationHistory();
            VERIFY_ARE_EQUAL(0u, item.NotificationHistoryCount());
            VERIFY_ARE_EQUAL(0u, item.Notifications().Size());

            for (uint32_t paneId = 0; paneId < 101; ++paneId)
            {
                item.AddNotification(surfaceId, paneId, L"Agent", L"History entry");
            }
            VERIFY_ARE_EQUAL(100u, item.UnreadCount());
            VERIFY_ARE_EQUAL(100u, item.NotificationHistoryCount());
            VERIFY_ARE_EQUAL(1u, item.Notifications().GetAt(0).PaneId());
            VERIFY_ARE_EQUAL(100u, item.Notifications().GetAt(99).PaneId());
        });
    }

    void TabTests::WorkspaceNotificationRefreshIsBounded()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto tab = page->_tabs.GetAt(0);
            const auto items = winrt::single_threaded_observable_vector<winrt::TerminalApp::WorkspaceItemViewModel>();
            constexpr uint32_t workspaceCount = 12;
            constexpr uint32_t notificationsPerWorkspace = 125;

            for (uint32_t workspaceIndex = 0; workspaceIndex < workspaceCount; ++workspaceIndex)
            {
                const winrt::TerminalApp::WorkspaceItemViewModel item{ tab };
                const auto surfaceId = winrt::get_self<winrt::TerminalApp::implementation::WorkspaceItemViewModel>(item)->SurfaceIdForTab(tab);
                for (uint32_t notificationIndex = 0; notificationIndex < notificationsPerWorkspace; ++notificationIndex)
                {
                    item.AddNotification(surfaceId, notificationIndex, L"Stress", winrt::to_hstring(notificationIndex));
                }
                VERIFY_ARE_EQUAL(100u, item.NotificationHistoryCount());
                items.Append(item);
            }

            page->_workspaceSidebar.WorkspaceList().ItemsSource(items);
            uint32_t vectorChangeCount = 0;
            const auto vectorChangedRevoker = page->_workspaceSidebar.NotificationHistory().VectorChanged(winrt::auto_revoke, [&](auto&&, auto&&) {
                ++vectorChangeCount;
            });

            constexpr uint32_t refreshCount = 25;
            const auto startedAt = std::chrono::steady_clock::now();
            for (uint32_t refreshIndex = 0; refreshIndex < refreshCount; ++refreshIndex)
            {
                page->_workspaceSidebar.RefreshNotifications();
            }
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt);

            constexpr uint32_t maximumNotificationHistory = 1000;
            VERIFY_ARE_EQUAL(maximumNotificationHistory, page->_workspaceSidebar.NotificationHistory().Size());
            VERIFY_ARE_EQUAL(1u, vectorChangeCount);
            Log::Comment(NoThrowString().Format(L"25 notification projection refreshes completed in %lld ms", elapsed.count()));
        });
    }

    void TabTests::PaneAttentionState()
    {
        const auto page = _commonSetup();
        TestOnUIThread([&]() {
            const auto tab = page->_GetFocusedTabImpl();
            VERIFY_IS_NOT_NULL(tab);
            const auto pane = tab->GetActivePane();
            VERIFY_IS_NOT_NULL(pane);

            const auto item = page->_WorkspaceItemForTab(*tab);
            VERIFY_IS_NOT_NULL(item);
            VERIFY_IS_TRUE(page->_RecordWorkspaceNotification(tab, pane->GetContent(), L"Agent", L"Input required"));
            VERIFY_IS_TRUE(pane->HasAttention());
            VERIFY_ARE_EQUAL(1u, item.UnreadCount());

            VERIFY_IS_TRUE(page->_FocusWorkspaceNotification(item));
            VERIFY_IS_FALSE(pane->HasAttention());
            VERIFY_ARE_EQUAL(0u, item.UnreadCount());
            VERIFY_ARE_EQUAL(1u, item.NotificationHistoryCount());
            VERIFY_IS_TRUE(item.Notifications().GetAt(0).IsRead());

            page->_RefreshWorkspaceNotifications();
            VERIFY_ARE_EQUAL(1u, page->_workspaceSidebar.NotificationHistory().Size());
            page->_ClearAllWorkspaceNotificationHistory();
            VERIFY_ARE_EQUAL(0u, page->_workspaceSidebar.NotificationHistory().Size());
        });
    }

    // Method Description:
    // - This is a helper to set up a TerminalPage for a unittest. This method
    //   does a couple things:
    //   * Create()'s a TerminalPage with the given settings. Constructing a
    //     TerminalPage so that we can get at its implementation is wacky, so
    //     this helper will do it correctly for you, even if this doesn't make a
    //     ton of sense on the surface. This is also why you need to pass both a
    //     projection and a com_ptr to this method.
    //   * It will use the provided settings object to initialize the TerminalPage
    //   * It will add the TerminalPage to the test Application, so that we can
    //     get actual layout events. Much of the Terminal assumes there's a
    //     non-zero ActualSize to the Terminal window, and adding the Page to
    //     the Application will make it behave as expected.
    //   * It will wait for the TerminalPage to finish initialization before
    //     returning control to the caller. It does this by creating an event and
    //     only setting the event when the TerminalPage raises its Initialized
    //     event, to signal that startup is complete. At this point, there will
    //     be one tab with the default profile in the page.
    //   * It will also ensure that the first tab is focused, since that happens
    //     asynchronously in the application typically.
    // Arguments:
    // - page: a TerminalPage implementation ptr that will receive the new TerminalPage instance
    // - initialSettings: a CascadiaSettings to initialize the TerminalPage with.
    // Return Value:
    // - <none>
    void TabTests::WorkspaceVimModeSearchRouting()
    {
        const CascadiaSettings settings{ LR"({
            "profiles":{"defaults":{"experimental.vimMode":true,"closeOnExit":"never"},"list":[{"name":"vim-search"}]}
        })",
                                         {} };
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page;
        _initializeTerminalPage(page, settings);
        winrt::Microsoft::Terminal::Control::TermControl control{ nullptr };
        winrt::Microsoft::Terminal::Control::ControlCore core{ nullptr };
        winrt::com_ptr<WorkspaceDirectoryConnection> connection;
        FrameworkElement searchBox{ nullptr };
        const auto invoke = [](const FrameworkElement& element) {
            using namespace winrt::Windows::UI::Xaml::Automation;
            const auto peer = Peers::FrameworkElementAutomationPeer::CreatePeerForElement(element);
            peer.GetPattern(Peers::PatternInterface::Invoke).as<Provider::IInvokeProvider>().Invoke();
        };
        const auto press = [&](const uint32_t key) {
            const auto scan = static_cast<uint8_t>(MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
            VERIFY_IS_TRUE(control.OnDirectKeyEvent(key, scan, false, true));
            // Slash transfers focus to the search box before its key-up.
            control.OnDirectKeyEvent(key, scan, false, false);
        };
        TestOnUIThread([&]() {
            control = page->_GetActiveControl();
            core = _contentManager->TryLookupCore(control.ContentId()).Core();
            connection = winrt::make_self<WorkspaceDirectoryConnection>();
            control.Connection(*connection);
            core.Initialize(600, 400, 1.0f);
            connection->TerminalOutput.raise(winrt_wstring_to_array_view(L"alpha hit beta hit\r"));
            VERIFY_IS_TRUE(core.EnterVimMode());
            press(VK_OEM_2);
            searchBox = control.FindName(L"SearchBox").as<FrameworkElement>();
        });
        auto focused = false;
        for (int attempt = 0; attempt < 30 && !focused; ++attempt)
        {
            TestOnUIThread([&]() { focused = control.SearchBoxEditInFocus(); });
            if (!focused)
            {
                Sleep(50);
            }
        }
        VERIFY_IS_TRUE(focused);
        TestOnUIThread([&]() {
            const auto before = core.SelectionInfo();
            searchBox.FindName(L"TextBox").as<TextBox>().Text(L"hit");
            VERIFY_ARE_EQUAL(before.StartPos.X, core.SelectionInfo().StartPos.X);
            VERIFY_ARE_EQUAL(before.StartPos.Y, core.SelectionInfo().StartPos.Y);
            VERIFY_IS_TRUE(core.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Normal);
            invoke(searchBox.FindName(L"CloseButton").as<FrameworkElement>());
        });
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(0, core.SelectionInfo().StartPos.X);
            press('2');
            press('L');
            VERIFY_ARE_EQUAL(2, core.SelectionInfo().EndPos.X);
            press(VK_OEM_2);
        });
        TestOnUIThread([&]() {
            searchBox.FindName(L"TextBox").as<TextBox>().Text(L"missing");
            invoke(searchBox.FindName(L"CloseButton").as<FrameworkElement>());
        });
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(2, core.SelectionInfo().EndPos.X);
            VERIFY_IS_TRUE(core.VimModeState() == winrt::Microsoft::Terminal::Control::VimMode::Normal);
            VERIFY_IS_TRUE(connection->Input.empty());
            core.ExitVimMode();
        });
    }

    void TabTests::_initializeTerminalPage(winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage>& page,
                                           CascadiaSettings initialSettings)
    {
        // This is super wacky, but we can't just initialize the
        // com_ptr<impl::TerminalPage> in the lambda and assign it back out of
        // the lambda. We'll crash trying to get a weak_ref to the TerminalPage
        // during TerminalPage::Create() below.
        //
        // Instead, create the winrt object, then get a com_ptr to the
        // implementation _from_ the winrt object. This seems to work, even if
        // it's weird.
        winrt::TerminalApp::TerminalPage projectedPage{ nullptr };

        _windowProperties = winrt::make_self<winrt::TerminalApp::implementation::WindowProperties>();
        winrt::TerminalApp::WindowProperties props = *_windowProperties;
        _contentManager = winrt::make_self<winrt::TerminalApp::implementation::ContentManager>();
        winrt::TerminalApp::ContentManager contentManager = *_contentManager;
        Log::Comment(NoThrowString().Format(L"Construct the TerminalPage"));
        auto result = RunOnUIThread([&projectedPage, &page, initialSettings, props, contentManager]() {
            projectedPage = winrt::TerminalApp::TerminalPage(props, contentManager);
            page.copy_from(winrt::get_self<winrt::TerminalApp::implementation::TerminalPage>(projectedPage));
            page->SetSettings(initialSettings, false);
        });
        VERIFY_SUCCEEDED(result);

        VERIFY_IS_NOT_NULL(page);
        VERIFY_IS_NOT_NULL(page->_settings);

        ::details::Event waitForInitEvent;
        if (!waitForInitEvent.IsValid())
        {
            VERIFY_SUCCEEDED(HRESULT_FROM_WIN32(::GetLastError()));
        }
        page->Initialized([&waitForInitEvent](auto&&, auto&&) {
            waitForInitEvent.Set();
        });

        Log::Comment(L"Create() the TerminalPage");

        result = RunOnUIThread([&page]() {
            VERIFY_IS_NOT_NULL(page);
            VERIFY_IS_NOT_NULL(page->_settings);
            page->Create();
            Log::Comment(L"Create()'d the page successfully");

            // Build a NewTab action, to make sure we start with one. The real
            // Terminal will always get one from AppCommandlineArgs.
            NewTerminalArgs newTerminalArgs{};
            NewTabArgs args{ newTerminalArgs };
            ActionAndArgs newTabAction{ ShortcutAction::NewTab, args };
            // push the arg onto the front
            page->_startupActions.push_back(std::move(newTabAction));
            Log::Comment(L"Added a single newTab action");

            auto app = ::winrt::Windows::UI::Xaml::Application::Current();

            winrt::TerminalApp::TerminalPage pp = *page;
            winrt::Windows::UI::Xaml::Window::Current().Content(pp);
            winrt::Windows::UI::Xaml::Window::Current().Activate();
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Wait for the page to finish initializing...");
        VERIFY_SUCCEEDED(waitForInitEvent.Wait());
        Log::Comment(L"...Done");

        result = RunOnUIThread([&page]() {
            // In the real app, this isn't a problem, but doesn't happen
            // reliably in the unit tests.
            Log::Comment(L"Ensure we set the first tab as the selected one.");
            auto tab = page->_tabs.GetAt(0);
            auto tabImpl = page->_GetTabImpl(tab);
            page->_tabView.SelectedItem(tabImpl->TabViewItem());
            page->_UpdatedSelectedTab(tab);
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::TryInitializePage()
    {
        // This is a very simple test to prove we can create settings and a
        // TerminalPage and not only create them successfully, but also create a
        // tab using those settings successfully.

        // - - - IMPORTANT - - -
        // GH#14623: "closeOnExit": "never" is important for all test profiles. Without
        // it, the spawned process exits immediately in the UAP test environment,
        // and the default "automatic" close-on-exit behavior removes the
        // tab/pane asynchronously, racing against test assertions.
        static constexpr std::wstring_view settingsJson0{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "profiles": [
                {
                    "name" : "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "historySize": 1,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "historySize": 2,
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings0{ settingsJson0, {} };
        VERIFY_IS_NOT_NULL(settings0);

        // This is super wacky, but we can't just initialize the
        // com_ptr<impl::TerminalPage> in the lambda and assign it back out of
        // the lambda. We'll crash trying to get a weak_ref to the TerminalPage
        // during TerminalPage::Create() below.
        //
        // Instead, create the winrt object, then get a com_ptr to the
        // implementation _from_ the winrt object. This seems to work, even if
        // it's weird.
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings0);

        auto result = RunOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::TryDuplicateBadTab()
    {
        // * Create a tab with a profile with GUID 1
        // * Reload the settings so that GUID 1 is no longer in the list of profiles
        // * Try calling _DuplicateFocusedTab on tab 1
        // * No new tab should be created (and more importantly, the app should not crash)
        //
        // Created to test GH#2455

        static constexpr std::wstring_view settingsJson0{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "profiles": [
                {
                    "name" : "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "historySize": 1,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "historySize": 2,
                    "closeOnExit": "never"
                }
            ]
        })" };

        static constexpr std::wstring_view settingsJson1{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "profiles": [
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "historySize": 2,
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings0{ settingsJson0, {} };
        VERIFY_IS_NOT_NULL(settings0);

        CascadiaSettings settings1{ settingsJson1, {} };
        VERIFY_IS_NOT_NULL(settings1);

        const auto guid1 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");
        const auto guid2 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-2222-49a3-80bd-e8fdd045185c}");
        const auto guid3 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-3333-49a3-80bd-e8fdd045185c}");

        // This is super wacky, but we can't just initialize the
        // com_ptr<impl::TerminalPage> in the lambda and assign it back out of
        // the lambda. We'll crash trying to get a weak_ref to the TerminalPage
        // during TerminalPage::Create() below.
        //
        // Instead, create the winrt object, then get a com_ptr to the
        // implementation _from_ the winrt object. This seems to work, even if
        // it's weird.
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings0);

        auto result = RunOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Duplicate the first tab");
        result = RunOnUIThread([&page]() {
            page->_DuplicateFocusedTab();
            VERIFY_ARE_EQUAL(2u, page->_tabs.Size());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(NoThrowString().Format(
            L"Change the settings of the TerminalPage so the first profile is "
            L"no longer in the list of profiles"));
        result = RunOnUIThread([&page, settings1]() {
            page->_settings = settings1;
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Duplicate the tab, and don't crash");
        result = RunOnUIThread([&page]() {
            page->_DuplicateFocusedTab();
            VERIFY_ARE_EQUAL(3u, page->_tabs.Size(), L"We should successfully duplicate a tab hosting a deleted profile.");
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::TryDuplicateBadPane()
    {
        // * Create a tab with a profile with GUID 1
        // * Reload the settings so that GUID 1 is no longer in the list of profiles
        // * Try calling _SplitPane(Duplicate) on tab 1
        // * No new pane should be created (and more importantly, the app should not crash)
        //
        // Created to test GH#2455

        static constexpr std::wstring_view settingsJson0{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "profiles": [
                {
                    "name" : "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "historySize": 1,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "historySize": 2,
                    "closeOnExit": "never"
                }
            ]
        })" };

        static constexpr std::wstring_view settingsJson1{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "profiles": [
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "historySize": 2,
                    "closeOnExit": "never"
                }
            ]
        })" };

        CascadiaSettings settings0{ settingsJson0, {} };
        VERIFY_IS_NOT_NULL(settings0);

        CascadiaSettings settings1{ settingsJson1, {} };
        VERIFY_IS_NOT_NULL(settings1);

        const auto guid1 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");
        const auto guid2 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-2222-49a3-80bd-e8fdd045185c}");
        const auto guid3 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-3333-49a3-80bd-e8fdd045185c}");

        // This is super wacky, but we can't just initialize the
        // com_ptr<impl::TerminalPage> in the lambda and assign it back out of
        // the lambda. We'll crash trying to get a weak_ref to the TerminalPage
        // during TerminalPage::Create() below.
        //
        // Instead, create the winrt object, then get a com_ptr to the
        // implementation _from_ the winrt object. This seems to work, even if
        // it's weird.
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings0);

        auto result = RunOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
        });
        VERIFY_SUCCEEDED(result);

        result = RunOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(1, tab->GetLeafPaneCount());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(NoThrowString().Format(L"Duplicate the first pane"));
        result = RunOnUIThread([&page]() {
            const auto workspaceId = page->_WorkspaceIdForTab(page->_GetFocusedTab());
            page->_SplitPane(nullptr,
                             SplitDirection::Automatic,
                             0.5f,
                             page->_MakePane(nullptr, page->_GetFocusedTab(), nullptr, true, workspaceId),
                             workspaceId);

            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, tab->GetLeafPaneCount());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(NoThrowString().Format(
            L"Change the settings of the TerminalPage so the first profile is "
            L"no longer in the list of profiles"));
        result = RunOnUIThread([&page, settings1]() {
            page->_settings = settings1;
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(NoThrowString().Format(L"Duplicate the pane, and don't crash"));
        result = RunOnUIThread([&page]() {
            const auto workspaceId = page->_WorkspaceIdForTab(page->_GetFocusedTab());
            page->_SplitPane(nullptr,
                             SplitDirection::Automatic,
                             0.5f,
                             page->_MakePane(nullptr, page->_GetFocusedTab(), nullptr, true, workspaceId),
                             workspaceId);

            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(3,
                             tab->GetLeafPaneCount(),
                             L"We should successfully duplicate a pane hosting a deleted profile.");
        });
        VERIFY_SUCCEEDED(result);

        auto cleanup = wil::scope_exit([] {
            auto result = RunOnUIThread([]() {
                // There's something causing us to crash north of
                // TSFInputControl::NotifyEnter, or LayoutRequested. It's very
                // unclear what that issue is. Since these tests don't run in
                // CI, simply log a message so that the dev running these tests
                // knows it's expected.
                Log::Comment(L"This test often crashes on cleanup, even when it succeeds. If it succeeded, then crashes, that's okay.");
            });
            VERIFY_SUCCEEDED(result);
        });
    }

    // Method Description:
    // - This is a helper method for setting up a TerminalPage with some common
    //   settings, and creating the first tab.
    // Arguments:
    // - <none>
    // Return Value:
    // - The initialized TerminalPage, ready to use.
    winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> TabTests::_commonSetup()
    {
        static constexpr std::wstring_view settingsJson0{ LR"(
        {
            "defaultProfile": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
            "showTabsInTitlebar": false,
            "profiles": [
                {
                    "name" : "profile0",
                    "guid": "{6239a42c-1111-49a3-80bd-e8fdd045185c}",
                    "tabTitle" : "Profile 0",
                    "historySize": 1,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile1",
                    "guid": "{6239a42c-2222-49a3-80bd-e8fdd045185c}",
                    "tabTitle" : "Profile 1",
                    "historySize": 2,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile2",
                    "guid": "{6239a42c-3333-49a3-80bd-e8fdd045185c}",
                    "tabTitle" : "Profile 2",
                    "historySize": 3,
                    "closeOnExit": "never"
                },
                {
                    "name" : "profile3",
                    "guid": "{6239a42c-4444-49a3-80bd-e8fdd045185c}",
                    "tabTitle" : "Profile 3",
                    "historySize": 4,
                    "closeOnExit": "never"
                }
            ],
            "schemes":
            [
                {
                    "name": "Campbell",
                    "foreground": "#CCCCCC",
                    "background": "#0C0C0C",
                    "cursorColor": "#FFFFFF",
                    "black": "#0C0C0C",
                    "red": "#C50F1F",
                    "green": "#13A10E",
                    "yellow": "#C19C00",
                    "blue": "#0037DA",
                    "purple": "#881798",
                    "cyan": "#3A96DD",
                    "white": "#CCCCCC",
                    "brightBlack": "#767676",
                    "brightRed": "#E74856",
                    "brightGreen": "#16C60C",
                    "brightYellow": "#F9F1A5",
                    "brightBlue": "#3B78FF",
                    "brightPurple": "#B4009E",
                    "brightCyan": "#61D6D6",
                    "brightWhite": "#F2F2F2"
                },
                {
                    "name": "Vintage",
                    "foreground": "#C0C0C0",
                    "background": "#000000",
                    "cursorColor": "#FFFFFF",
                    "black": "#000000",
                    "red": "#800000",
                    "green": "#008000",
                    "yellow": "#808000",
                    "blue": "#000080",
                    "purple": "#800080",
                    "cyan": "#008080",
                    "white": "#C0C0C0",
                    "brightBlack": "#808080",
                    "brightRed": "#FF0000",
                    "brightGreen": "#00FF00",
                    "brightYellow": "#FFFF00",
                    "brightBlue": "#0000FF",
                    "brightPurple": "#FF00FF",
                    "brightCyan": "#00FFFF",
                    "brightWhite": "#FFFFFF"
                },
                {
                    "name": "One Half Light",
                    "foreground": "#383A42",
                    "background": "#FAFAFA",
                    "cursorColor": "#4F525D",
                    "black": "#383A42",
                    "red": "#E45649",
                    "green": "#50A14F",
                    "yellow": "#C18301",
                    "blue": "#0184BC",
                    "purple": "#A626A4",
                    "cyan": "#0997B3",
                    "white": "#FAFAFA",
                    "brightBlack": "#4F525D",
                    "brightRed": "#DF6C75",
                    "brightGreen": "#98C379",
                    "brightYellow": "#E4C07A",
                    "brightBlue": "#61AFEF",
                    "brightPurple": "#C577DD",
                    "brightCyan": "#56B5C1",
                    "brightWhite": "#FFFFFF"
                }
            ]
        })" };

        CascadiaSettings settings0{ settingsJson0, {} };
        VERIFY_IS_NOT_NULL(settings0);

        const auto guid1 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-1111-49a3-80bd-e8fdd045185c}");
        const auto guid2 = Microsoft::Console::Utils::GuidFromString(L"{6239a42c-2222-49a3-80bd-e8fdd045185c}");

        // This is super wacky, but we can't just initialize the
        // com_ptr<impl::TerminalPage> in the lambda and assign it back out of
        // the lambda. We'll crash trying to get a weak_ref to the TerminalPage
        // during TerminalPage::Create() below.
        //
        // Instead, create the winrt object, then get a com_ptr to the
        // implementation _from_ the winrt object. This seems to work, even if
        // it's weird.
        winrt::com_ptr<winrt::TerminalApp::implementation::TerminalPage> page{ nullptr };
        _initializeTerminalPage(page, settings0);

        auto result = RunOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
        });
        VERIFY_SUCCEEDED(result);

        return page;
    }

    void TabTests::TryZoomPane()
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"IsolationLevel", L"Method")
        END_TEST_METHOD_PROPERTIES()

        auto page = _commonSetup();

        Log::Comment(L"Create a second pane");
        auto result = RunOnUIThread([&page]() {
            SplitPaneArgs args{ SplitType::Duplicate };
            ActionEventArgs eventArgs{ args };
            page->_HandleSplitPane(nullptr, eventArgs);
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));

            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Zoom in on the pane");
        result = RunOnUIThread([&page]() {
            ActionEventArgs eventArgs{};
            page->_HandleTogglePaneZoom(nullptr, eventArgs);
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_TRUE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Zoom out of the pane");
        result = RunOnUIThread([&page]() {
            ActionEventArgs eventArgs{};
            page->_HandleTogglePaneZoom(nullptr, eventArgs);
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::MoveFocusFromZoomedPane()
    {
        auto page = _commonSetup();

        Log::Comment(L"Create a second pane");
        auto result = RunOnUIThread([&page]() {
            // Set up action
            SplitPaneArgs args{ SplitType::Duplicate };
            ActionEventArgs eventArgs{ args };
            page->_HandleSplitPane(nullptr, eventArgs);
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));

            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Zoom in on the pane");
        result = RunOnUIThread([&page]() {
            // Set up action
            ActionEventArgs eventArgs{};

            page->_HandleTogglePaneZoom(nullptr, eventArgs);

            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_TRUE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Move focus. We should still be zoomed.");
        result = RunOnUIThread([&page]() {
            // Set up action
            MoveFocusArgs args{ FocusDirection::Left };
            ActionEventArgs eventArgs{ args };

            page->_HandleMoveFocus(nullptr, eventArgs);

            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_TRUE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::CloseZoomedPane()
    {
        auto page = _commonSetup();

        Log::Comment(L"Create a second pane");
        auto result = RunOnUIThread([&page]() {
            // Set up action
            SplitPaneArgs args{ SplitType::Duplicate };
            ActionEventArgs eventArgs{ args };
            page->_HandleSplitPane(nullptr, eventArgs);
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));

            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Zoom in on the pane");
        result = RunOnUIThread([&page]() {
            // Set up action
            ActionEventArgs eventArgs{};

            page->_HandleTogglePaneZoom(nullptr, eventArgs);

            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(2, firstTab->GetLeafPaneCount());
            VERIFY_IS_TRUE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        Log::Comment(L"Close Pane. This should cause us to un-zoom, and remove the second pane from the tree");
        result = RunOnUIThread([&page]() {
            // Set up action
            ActionEventArgs eventArgs{};

            page->_HandleClosePane(nullptr, eventArgs);

            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);

        // Introduce a slight delay to let the events finish propagating
        Sleep(250);

        Log::Comment(L"Check to ensure there's only one pane left.");

        result = RunOnUIThread([&page]() {
            auto firstTab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(1, firstTab->GetLeafPaneCount());
            VERIFY_IS_FALSE(firstTab->IsZoomed());
        });
        VERIFY_SUCCEEDED(result);
    }

    void TabTests::SwapPanes()
    {
        auto page = _commonSetup();

        Log::Comment(L"Setup 4 panes.");
        // Create the following layout
        // -------------------
        // |   1    |   2    |
        // |        |        |
        // -------------------
        // |   3    |   4    |
        // |        |        |
        // -------------------
        uint32_t firstId = 0, secondId = 0, thirdId = 0, fourthId = 0;
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(1u, page->_tabs.Size());
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            firstId = tab->_activePane->Id().value();
            // We start with 1 tab, split vertically to get
            // -------------------
            // |   1    |   2    |
            // |        |        |
            // -------------------
            const auto workspaceId = page->_WorkspaceIdForTab(page->_GetFocusedTab());
            page->_SplitPane(nullptr,
                             SplitDirection::Right,
                             0.5f,
                             page->_MakePane(nullptr, page->_GetFocusedTab(), nullptr, true, workspaceId),
                             workspaceId);
            secondId = tab->_activePane->Id().value();
        });
        Sleep(250);
        TestOnUIThread([&]() {
            // After this the `2` pane is focused, go back to `1` being focused
            page->_MoveFocus(FocusDirection::Left);
        });
        Sleep(250);
        TestOnUIThread([&]() {
            // Split again to make the 3rd tab
            // -------------------
            // |   1    |        |
            // |        |        |
            // ---------|   2    |
            // |   3    |        |
            // |        |        |
            // -------------------
            const auto workspaceId = page->_WorkspaceIdForTab(page->_GetFocusedTab());
            page->_SplitPane(nullptr,
                             SplitDirection::Down,
                             0.5f,
                             page->_MakePane(nullptr, page->_GetFocusedTab(), nullptr, true, workspaceId),
                             workspaceId);
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            // Split again to make the 3rd tab
            thirdId = tab->_activePane->Id().value();
        });
        Sleep(250);
        TestOnUIThread([&]() {
            // After this the `3` pane is focused, go back to `2` being focused
            page->_MoveFocus(FocusDirection::Right);
        });
        Sleep(250);
        TestOnUIThread([&]() {
            // Split to create the final pane
            // -------------------
            // |   1    |   2    |
            // |        |        |
            // -------------------
            // |   3    |   4    |
            // |        |        |
            // -------------------
            const auto workspaceId = page->_WorkspaceIdForTab(page->_GetFocusedTab());
            page->_SplitPane(nullptr,
                             SplitDirection::Down,
                             0.5f,
                             page->_MakePane(nullptr, page->_GetFocusedTab(), nullptr, true, workspaceId),
                             workspaceId);
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            fourthId = tab->_activePane->Id().value();
        });

        Sleep(250);
        TestOnUIThread([&]() {
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(4, tab->GetLeafPaneCount());
            // just to be complete, make sure we actually have 4 different ids
            VERIFY_ARE_NOT_EQUAL(firstId, fourthId);
            VERIFY_ARE_NOT_EQUAL(secondId, fourthId);
            VERIFY_ARE_NOT_EQUAL(thirdId, fourthId);
            VERIFY_ARE_NOT_EQUAL(firstId, thirdId);
            VERIFY_ARE_NOT_EQUAL(secondId, thirdId);
            VERIFY_ARE_NOT_EQUAL(firstId, secondId);
        });

        // Gratuitous use of sleep to make sure that the UI has updated properly
        // after each operation.
        Sleep(250);
        // Now try to move the pane through the tree
        Log::Comment(L"Move pane to the left. This should swap panes 3 and 4");
        // -------------------
        // |   1    |   2    |
        // |        |        |
        // -------------------
        // |   4    |   3    |
        // |        |        |
        // -------------------
        TestOnUIThread([&]() {
            // Set up action
            SwapPaneArgs args{ FocusDirection::Left };
            ActionEventArgs eventArgs{ args };

            page->_HandleSwapPane(nullptr, eventArgs);
        });

        Sleep(250);

        TestOnUIThread([&]() {
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(4, tab->GetLeafPaneCount());
            // Our currently focused pane should be `4`
            VERIFY_ARE_EQUAL(fourthId, tab->_activePane->Id().value());

            // Inspect the tree to make sure we swapped
            VERIFY_ARE_EQUAL(fourthId, tab->_rootPane->_firstChild->_secondChild->Id().value());
            VERIFY_ARE_EQUAL(thirdId, tab->_rootPane->_secondChild->_secondChild->Id().value());
        });

        Sleep(250);

        Log::Comment(L"Move pane to up. This should swap panes 1 and 4");
        // -------------------
        // |   4    |   2    |
        // |        |        |
        // -------------------
        // |   1    |   3    |
        // |        |        |
        // -------------------
        TestOnUIThread([&]() {
            // Set up action
            SwapPaneArgs args{ FocusDirection::Up };
            ActionEventArgs eventArgs{ args };

            page->_HandleSwapPane(nullptr, eventArgs);
        });

        Sleep(250);

        TestOnUIThread([&]() {
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(4, tab->GetLeafPaneCount());
            // Our currently focused pane should be `4`
            VERIFY_ARE_EQUAL(fourthId, tab->_activePane->Id().value());

            // Inspect the tree to make sure we swapped
            VERIFY_ARE_EQUAL(fourthId, tab->_rootPane->_firstChild->_firstChild->Id().value());
            VERIFY_ARE_EQUAL(firstId, tab->_rootPane->_firstChild->_secondChild->Id().value());
        });

        Sleep(250);

        Log::Comment(L"Move pane to the right. This should swap panes 2 and 4");
        // -------------------
        // |   2    |   4    |
        // |        |        |
        // -------------------
        // |   1    |   3    |
        // |        |        |
        // -------------------
        TestOnUIThread([&]() {
            // Set up action
            SwapPaneArgs args{ FocusDirection::Right };
            ActionEventArgs eventArgs{ args };

            page->_HandleSwapPane(nullptr, eventArgs);
        });

        Sleep(250);

        TestOnUIThread([&]() {
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(4, tab->GetLeafPaneCount());
            // Our currently focused pane should be `4`
            VERIFY_ARE_EQUAL(fourthId, tab->_activePane->Id().value());

            // Inspect the tree to make sure we swapped
            VERIFY_ARE_EQUAL(fourthId, tab->_rootPane->_secondChild->_firstChild->Id().value());
            VERIFY_ARE_EQUAL(secondId, tab->_rootPane->_firstChild->_firstChild->Id().value());
        });

        Sleep(250);

        Log::Comment(L"Move pane down. This should swap panes 3 and 4");
        // -------------------
        // |   2    |   3    |
        // |        |        |
        // -------------------
        // |   1    |   4    |
        // |        |        |
        // -------------------
        TestOnUIThread([&]() {
            // Set up action
            SwapPaneArgs args{ FocusDirection::Down };
            ActionEventArgs eventArgs{ args };

            page->_HandleSwapPane(nullptr, eventArgs);
        });

        Sleep(250);

        TestOnUIThread([&]() {
            auto tab = page->_GetTabImpl(page->_tabs.GetAt(0));
            VERIFY_ARE_EQUAL(4, tab->GetLeafPaneCount());
            // Our currently focused pane should be `4`
            VERIFY_ARE_EQUAL(fourthId, tab->_activePane->Id().value());

            // Inspect the tree to make sure we swapped
            VERIFY_ARE_EQUAL(fourthId, tab->_rootPane->_secondChild->_secondChild->Id().value());
            VERIFY_ARE_EQUAL(thirdId, tab->_rootPane->_secondChild->_firstChild->Id().value());
        });
    }

    void TabTests::NextMRUTab()
    {
        // This is a test for GH#8025 - we want to make sure that MRU tab
        // ordering works correctly and that in-order/disabled switching works.
        //
        // Note: We test MRU ordering directly rather than going through the
        // command palette tab switcher, because the palette's anchor key
        // handling auto-dismisses when no modifier keys are held (which we
        // can't simulate in the test environment).

        auto page = _commonSetup();

        Log::Comment(L"Create Tab[1]");
        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 1 };
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(2u, page->_tabs.Size());

        Log::Comment(L"Create Tab[2]");
        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 2 };
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(3u, page->_tabs.Size());

        Log::Comment(L"Create Tab[3]");
        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 3 };
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(4u, page->_tabs.Size());

        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(3u, focusedIndex, L"Verify Tab[3] is focused");
        });

        Log::Comment(L"Select Tab[1]");
        TestOnUIThread([&page]() {
            page->_SelectTab(1);
        });

        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(1u, focusedIndex, L"Verify Tab[1] is focused");
        });

        // MRU order should now be: Tab[1], Tab[3], Tab[2], Tab[0]
        // Verify the MRU list directly.
        Log::Comment(L"Verify MRU order: MRU[0]=Tab[1], MRU[1]=Tab[3]");
        TestOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(4u, page->_mruTabs.Size());
            uint32_t mruIdx;
            page->_tabs.IndexOf(page->_mruTabs.GetAt(0), mruIdx);
            VERIFY_ARE_EQUAL(1u, mruIdx, L"MRU[0] should be Tab[1] (most recent)");
            page->_tabs.IndexOf(page->_mruTabs.GetAt(1), mruIdx);
            VERIFY_ARE_EQUAL(3u, mruIdx, L"MRU[1] should be Tab[3] (last tab added)");
        });

        Log::Comment(L"Select MRU[1]=Tab[3] directly");
        TestOnUIThread([&page]() {
            // The next MRU tab after Tab[1] is Tab[3]
            uint32_t nextMruIdx;
            page->_tabs.IndexOf(page->_mruTabs.GetAt(1), nextMruIdx);
            page->_SelectTab(nextMruIdx);
        });

        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(3u, focusedIndex, L"Verify Tab[3] is focused");
        });

        Log::Comment(L"Select MRU[1]=Tab[1] directly");
        TestOnUIThread([&page]() {
            uint32_t nextMruIdx;
            page->_tabs.IndexOf(page->_mruTabs.GetAt(1), nextMruIdx);
            page->_SelectTab(nextMruIdx);
        });

        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(1u, focusedIndex, L"Verify Tab[1] is focused");
        });

        // The Disabled tab switcher mode uses direct index-based switching
        // without the command palette, so it works in the test environment.
        Log::Comment(L"Change the tab switch order to not use the tab switcher (which is in-order always)");
        page->_settings.WindowSettingsDefaults().TabSwitcherMode(TabSwitcherMode::Disabled);

        Log::Comment(L"Switch to the next in-order tab: Tab[2]");
        TestOnUIThread([&page]() {
            page->_SelectNextTab(true, nullptr);
        });
        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(2u, focusedIndex, L"Verify Tab[2] is focused");
        });

        Log::Comment(L"Switch to the next in-order tab: Tab[3]");
        TestOnUIThread([&page]() {
            page->_SelectNextTab(true, nullptr);
        });
        TestOnUIThread([&page]() {
            auto focusedIndex = page->_GetFocusedTabIndex().value_or(-1);
            VERIFY_ARE_EQUAL(3u, focusedIndex, L"Verify Tab[3] is focused");
        });
    }

    void TabTests::WorkspaceQuickJumpPalette()
    {
        auto page = _commonSetup();
        TestOnUIThread([&page]() {
            for (const auto& binding : CascadiaSettings::LoadDefaults().ActionMap().KeyBindings())
            {
                page->_settings.ActionMap().AddAction(binding.Value(), binding.Key());
            }
            page->_SidebarController().Enabled = true;
            page->_OpenNewTab(NewTerminalArgs{ 1 });
            const auto target = page->_GetFocusedTab();
            page->_GetTabImpl(target)->Title(L"UniqueQuickJumpTarget");
            page->_SelectTab(0);
            const auto palette = page->LoadCommandPalette();
            const auto impl = winrt::get_self<winrt::TerminalApp::implementation::CommandPalette>(palette);
            const auto original = page->_GetFocusedTab();
            page->_desktopUsageFeatureEnabled = true;
            page->_usageSnapshot.GeneratedAtMs = INT64_MAX;
            page->_usageSnapshot.Codex.Breakdown7d.TotalTokens = 123456;
            page->_usageSnapshot.Codex.PrimaryLimit = { true, 28.0, 300, 0 };
            page->_usageSnapshot.Codex.Breakdown24h.TotalTokens = 3000;
            page->_usageSnapshot.Claude.Breakdown24h.TotalTokens = 1000;
            const auto toggle = [&]() {
                VERIFY_IS_TRUE(page->_bindings->TryKeyChord({ VirtualKeyModifiers::Menu, 'J', 0 }));
            };
            toggle();
            VERIFY_IS_TRUE(palette.Visibility() == Visibility::Visible);
            palette.UpdateLayout();
            VERIFY_IS_TRUE(impl->_searchBox() == impl->_jumpSearchBox());
            VERIFY_IS_TRUE(impl->_jumpShade().Visibility() == Visibility::Visible);
            VERIFY_IS_TRUE(impl->_standardSearchBox().Visibility() == Visibility::Collapsed);
            VERIFY_IS_TRUE(impl->_jumpFooter().Visibility() == Visibility::Visible);
            VERIFY_ARE_EQUAL(2, Grid::GetColumnSpan(palette));
            VERIFY_ARE_EQUAL(7u, impl->_jumpScopes().Children().Size());
            VERIFY_IS_TRUE(palette.FilteredActions().GetAt(0).JumpSelected());
            VERIFY_IS_FALSE(palette.FilteredActions().GetAt(0).JumpGroup().empty());
            VERIFY_ARE_EQUAL(5u, impl->_jumpMetrics().Children().Size());
            const auto usage = page->_QuickJumpUsage(L"all", L"24h");
            VERIFY_IS_TRUE(usage.Metrics.at(0).Percent == 75.0);
            VERIFY_IS_TRUE(usage.Metrics.at(1).Percent == 25.0);
            impl->_quickJumpClick(impl->_jumpDensity(), nullptr);
            VERIFY_ARE_EQUAL(815.0, impl->_backdrop().MaxWidth());
            VERIFY_ARE_EQUAL(44.0, palette.FilteredActions().GetAt(0).JumpRowHeight());
            impl->_quickJumpClick(impl->_jumpDensity(), nullptr);
            VERIFY_ARE_EQUAL(930.0, impl->_backdrop().MaxWidth());
            impl->_layoutQuickJump(480, 500);
            VERIFY_IS_TRUE(impl->_jumpPreview().Visibility() == Visibility::Collapsed);
            impl->_quickJumpClick(impl->_jumpPeek(), nullptr);
            VERIFY_IS_TRUE(impl->_jumpPreview().Visibility() == Visibility::Visible);
            impl->_quickJumpClick(impl->_jumpPeek(), nullptr);
            impl->_layoutQuickJump(930, 616);
            VERIFY_IS_TRUE(impl->_filteredActionsView().Visibility() == Visibility::Visible);
            impl->_searchBox().Text(L"?Codex 7d");
            impl->_filterTextChanged(nullptr, nullptr);
            VERIFY_ARE_EQUAL(1u, palette.FilteredActions().Size());
            VERIFY_IS_TRUE(impl->_jumpRange == L"7d");
            VERIFY_IS_TRUE(!impl->_jumpSummary().Text().empty());
            VERIFY_ARE_EQUAL(7u, impl->_jumpChart().Children().Size());
            VERIFY_ARE_EQUAL(1u, impl->_jumpMetrics().Children().Size());
            VERIFY_IS_TRUE(page->_QuickJumpUsage(L"codex", L"7d").Metrics.at(0).Percent == 72.0);
            impl->_searchBox().Text(L"#UniqueQuickJumpTarget");
            impl->_filterTextChanged(nullptr, nullptr);
            VERIFY_ARE_EQUAL(1u, palette.FilteredActions().Size());
            VERIFY_IS_TRUE(page->_GetFocusedTab() == original);
            impl->_dispatchCommand(palette.FilteredActions().GetAt(0));
            VERIFY_IS_TRUE(page->_GetFocusedTab() == target);
            VERIFY_IS_TRUE(impl->_jumpItems.empty());
            VERIFY_ARE_EQUAL(1u, impl->_recentJumps.size());
            page->_GetTabImpl(target)->Title(L"RenamedQuickJumpTarget");
            toggle();
            VERIFY_IS_TRUE(palette.FilteredActions().GetAt(0).Item().Name() == L"RenamedQuickJumpTarget");
            impl->_searchBox().Text(L"/");
            impl->_filterTextChanged(nullptr, nullptr);
            VERIFY_IS_TRUE(palette.FilteredActions().Size() > 0);
            toggle();
            VERIFY_IS_TRUE(palette.Visibility() == Visibility::Collapsed);
            palette.EnableCommandPaletteMode(CommandPaletteLaunchMode::Action);
            VERIFY_IS_TRUE(impl->_jumpScopeBar().Visibility() == Visibility::Collapsed);
            VERIFY_IS_TRUE(impl->_jumpShade().Visibility() == Visibility::Collapsed);
            VERIFY_IS_TRUE(impl->_jumpFooter().Visibility() == Visibility::Collapsed);
            VERIFY_IS_TRUE(impl->_searchBox() == impl->_standardSearchBox());
            VERIFY_IS_TRUE(impl->_standardSearchBox().Visibility() == Visibility::Visible);
            VERIFY_ARE_EQUAL(1, Grid::GetColumnSpan(palette));
            VERIFY_ARE_EQUAL(1, Grid::GetRowSpan(impl->_backdrop()));
            VERIFY_IS_TRUE(palette.PrefixCharacter() == L">");
            palette.SetTabs(page->_tabs, page->_mruTabs);
            palette.EnableTabSwitcherMode(0, TabSwitcherMode::InOrder);
            VERIFY_ARE_EQUAL(page->_tabs.Size(), palette.FilteredActions().Size());
            VERIFY_IS_TRUE(impl->_jumpSearchRow().Visibility() == Visibility::Collapsed);
            palette.EnableTabSearchMode();
            VERIFY_IS_TRUE(impl->_jumpPreview().Visibility() == Visibility::Collapsed);
        });
    }

    void TabTests::WorkspaceQuickJumpPaletteActionsViewModel()
    {
        TestOnUIThread([]() {
            const auto settings = CascadiaSettings::LoadDefaults();
            winrt::Microsoft::Terminal::Settings::Editor::ActionsViewModel actionsVM{ settings };
            VERIFY_IS_TRUE(actionsVM.CommandList().Size() > 0u);

            bool foundAgyAccounts = false;
            bool foundOpenSettings = false;
            for (const auto& cmdVM : actionsVM.CommandList())
            {
                if (cmdVM.ID() == L"Terminal.OpenAgyAccounts")
                {
                    foundAgyAccounts = true;
                    VERIFY_IS_NOT_NULL(cmdVM.ActionArgsVM());
                    VERIFY_IS_FALSE(cmdVM.ActionArgsVM().HasArgs());
                    VERIFY_IS_NOT_NULL(cmdVM.ActionArgsVM().ArgValues());
                    VERIFY_ARE_EQUAL(0u, cmdVM.ActionArgsVM().ArgValues().Size());
                }
                else if (cmdVM.ID() == L"Terminal.OpenSettingsUI")
                {
                    foundOpenSettings = true;
                    VERIFY_IS_NOT_NULL(cmdVM.ActionArgsVM());
                    VERIFY_IS_TRUE(cmdVM.ActionArgsVM().HasArgs());
                    VERIFY_IS_TRUE(cmdVM.ActionArgsVM().ArgValues().Size() > 0u);
                }
            }

            VERIFY_IS_TRUE(foundAgyAccounts);
            VERIFY_IS_TRUE(foundOpenSettings);
        });
    }

    void TabTests::VerifyCommandPaletteTabSwitcherOrder()
    {
        // This is a test for GH#8188 - we want to make sure that the MRU
        // ordering is correctly maintained as tabs are selected.
        //
        // Note: We verify MRU ordering directly rather than going through
        // the command palette tab switcher, because the palette's anchor key
        // handling auto-dismisses when no modifier keys are held (which we
        // can't simulate in the test environment).

        auto page = _commonSetup();

        Log::Comment(L"Create 3 additional tabs");
        RunOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 1 };
            page->_OpenNewTab(newTerminalArgs);
            page->_OpenNewTab(newTerminalArgs);
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(4u, page->_mruTabs.Size());

        Log::Comment(L"give alphabetical names to all tabs");
        TestOnUIThread([&page]() {
            page->_GetTabImpl(page->_tabs.GetAt(0))->Title(L"a");
        });
        TestOnUIThread([&page]() {
            page->_GetTabImpl(page->_tabs.GetAt(1))->Title(L"b");
        });
        TestOnUIThread([&page]() {
            page->_GetTabImpl(page->_tabs.GetAt(2))->Title(L"c");
        });
        TestOnUIThread([&page]() {
            page->_GetTabImpl(page->_tabs.GetAt(3))->Title(L"d");
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Sanity check the titles of our tabs are what we set them to.");

            VERIFY_ARE_EQUAL(L"a", page->_tabs.GetAt(0).Title());
            VERIFY_ARE_EQUAL(L"b", page->_tabs.GetAt(1).Title());
            VERIFY_ARE_EQUAL(L"c", page->_tabs.GetAt(2).Title());
            VERIFY_ARE_EQUAL(L"d", page->_tabs.GetAt(3).Title());

            // MRU order after creating Tab[0]-Tab[3]: MRU[0]=Tab[3], MRU[3]=Tab[0]
            VERIFY_ARE_EQUAL(L"d", page->_mruTabs.GetAt(0).Title());
            VERIFY_ARE_EQUAL(L"c", page->_mruTabs.GetAt(1).Title());
            VERIFY_ARE_EQUAL(L"b", page->_mruTabs.GetAt(2).Title());
            VERIFY_ARE_EQUAL(L"a", page->_mruTabs.GetAt(3).Title());
        });

        Log::Comment(L"Select Tab[0] through Tab[3] to establish MRU order");
        RunOnUIThread([&page]() {
            page->_UpdatedSelectedTab(page->_tabs.GetAt(0));
            page->_UpdatedSelectedTab(page->_tabs.GetAt(1));
            page->_UpdatedSelectedTab(page->_tabs.GetAt(2));
            page->_UpdatedSelectedTab(page->_tabs.GetAt(3));
        });

        Log::Comment(L"Verify MRU order: MRU[0]='d', MRU[1]='c', MRU[2]='b', MRU[3]='a'");
        VERIFY_ARE_EQUAL(4u, page->_mruTabs.Size());
        VERIFY_ARE_EQUAL(L"d", page->_mruTabs.GetAt(0).Title());
        VERIFY_ARE_EQUAL(L"c", page->_mruTabs.GetAt(1).Title());
        VERIFY_ARE_EQUAL(L"b", page->_mruTabs.GetAt(2).Title());
        VERIFY_ARE_EQUAL(L"a", page->_mruTabs.GetAt(3).Title());

        Log::Comment(L"Select Tab[2]='c' (MRU[1] after 'd')");
        TestOnUIThread([&page]() {
            page->_SelectTab(2);
        });

        Log::Comment(L"Verify MRU order updated: MRU[0]='c', MRU[1]='d', MRU[2]='b', MRU[3]='a'");
        TestOnUIThread([&page]() {
            VERIFY_ARE_EQUAL(L"c", page->_mruTabs.GetAt(0).Title());
            VERIFY_ARE_EQUAL(L"d", page->_mruTabs.GetAt(1).Title());
            VERIFY_ARE_EQUAL(L"b", page->_mruTabs.GetAt(2).Title());
            VERIFY_ARE_EQUAL(L"a", page->_mruTabs.GetAt(3).Title());
        });
    }

    void TabTests::TestWindowRenameSuccessful()
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"IsolationLevel", L"Method")
        END_TEST_METHOD_PROPERTIES()

        auto page = _commonSetup();
        page->RenameWindowRequested([&page, this](auto&&, const winrt::TerminalApp::RenameWindowRequestedArgs args) {
            // In the real terminal, this would bounce up to the monarch and
            // come back down. Instead, immediately call back and set the name.
            //
            // This replicates how TerminalWindow works
            _windowProperties->WindowName(args.ProposedName());
        });

        auto windowNameChanged = false;
        _windowProperties->PropertyChanged([&page, &windowNameChanged](auto&&, const winrt::WUX::Data::PropertyChangedEventArgs& args) mutable {
            if (args.PropertyName() == L"WindowNameForDisplay")
            {
                windowNameChanged = true;
            }
        });

        TestOnUIThread([&page]() {
            page->_RequestWindowRename(winrt::hstring{ L"Foo" });
        });
        TestOnUIThread([&]() {
            VERIFY_ARE_EQUAL(L"Foo", page->WindowProperties().WindowName());
            VERIFY_IS_TRUE(windowNameChanged,
                           L"The window name should have changed, and we should have raised a notification that WindowNameForDisplay changed");
        });
    }
    void TabTests::TestWindowRenameFailure()
    {
        BEGIN_TEST_METHOD_PROPERTIES()
            TEST_METHOD_PROPERTY(L"IsolationLevel", L"Method")
        END_TEST_METHOD_PROPERTIES()

        auto page = _commonSetup();
        auto windowNameChanged = false;

        page->PropertyChanged([&page, &windowNameChanged](auto&&, const winrt::WUX::Data::PropertyChangedEventArgs& args) mutable {
            if (args.PropertyName() == L"WindowNameForDisplay")
            {
                windowNameChanged = true;
            }
        });

        TestOnUIThread([&page]() {
            page->_RequestWindowRename(winrt::hstring{ L"Foo" });
        });
        TestOnUIThread([&]() {
            VERIFY_IS_FALSE(windowNameChanged,
                            L"The window name should not have changed, we should have rejected the change.");
        });
    }

    static til::color _getControlBackgroundColor(winrt::TerminalApp::implementation::ContentManager* contentManager,
                                                 const winrt::Microsoft::Terminal::Control::TermControl& c)
    {
        auto interactivity{ contentManager->TryLookupCore(c.ContentId()) };
        VERIFY_IS_NOT_NULL(interactivity);
        const auto core{ interactivity.Core() };
        return til::color{ core.BackgroundColor() };
    }

    void TabTests::TestPreviewCommitScheme()
    {
        Log::Comment(L"Preview a color scheme. Make sure it's applied, then committed accordingly");

        auto page = _commonSetup();
        VERIFY_IS_NOT_NULL(page);

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff0c0c0c }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate previewing the SetColorScheme action");
            SetColorSchemeArgs args{ L"Vintage" };
            ActionAndArgs actionAndArgs{ ShortcutAction::SetColorScheme, args };
            page->_PreviewAction(actionAndArgs);
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed to the preview");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff000000 }, backgroundColor);

            // And we should have stored a function to revert the change.
            VERIFY_ARE_EQUAL(1u, page->_restorePreviewFuncs.size());
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate committing the SetColorScheme action");

            SetColorSchemeArgs args{ L"Vintage" };
            page->_EndPreview();
            page->_HandleSetColorScheme(nullptr, ActionEventArgs{ args });
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff000000 }, backgroundColor);

            // After preview there should be no more restore functions to execute.
            VERIFY_ARE_EQUAL(0u, page->_restorePreviewFuncs.size());
        });

        Log::Comment(L"Sleep to let events propagate");
        // If you don't do this, we will _sometimes_ crash as we're tearing down
        // the control from this test as we start the next one. We crash
        // somewhere in the CursorPositionChanged handler. It's annoying, but
        // this works.
        Sleep(250);
    }

    void TabTests::TestPreviewDismissScheme()
    {
        Log::Comment(L"Preview a color scheme. Make sure it's applied, then dismissed accordingly");

        auto page = _commonSetup();
        VERIFY_IS_NOT_NULL(page);

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff0c0c0c }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate previewing the SetColorScheme action");
            SetColorSchemeArgs args{ L"Vintage" };
            ActionAndArgs actionAndArgs{ ShortcutAction::SetColorScheme, args };
            page->_PreviewAction(actionAndArgs);
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed to the preview");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff000000 }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate dismissing the SetColorScheme action");
            page->_EndPreview();
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be the same as it originally was");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff0c0c0c }, backgroundColor);
        });
        Log::Comment(L"Sleep to let events propagate");
        Sleep(250);
    }

    void TabTests::TestPreviewSchemeWhilePreviewing()
    {
        Log::Comment(L"Preview a color scheme, then preview another scheme. ");

        Log::Comment(L"Preview a color scheme. Make sure it's applied, then committed accordingly");

        auto page = _commonSetup();
        VERIFY_IS_NOT_NULL(page);

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff0c0c0c }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate previewing the SetColorScheme action");
            SetColorSchemeArgs args{ L"Vintage" };
            page->_PreviewColorScheme(args);
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed to the preview");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xff000000 }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Now, preview another scheme");
            SetColorSchemeArgs args{ L"One Half Light" };
            page->_PreviewColorScheme(args);
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed to the preview");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xffFAFAFA }, backgroundColor);
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Emulate committing the SetColorScheme action");

            SetColorSchemeArgs args{ L"One Half Light" };
            page->_EndPreview();
            page->_HandleSetColorScheme(nullptr, ActionEventArgs{ args });
        });

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"Color should be changed");
            const auto backgroundColor{ _getControlBackgroundColor(_contentManager.get(), activeControl) };
            VERIFY_ARE_EQUAL(til::color{ 0xffFAFAFA }, backgroundColor);
        });
        Log::Comment(L"Sleep to let events propagate");
        Sleep(250);
    }

    void TabTests::TestClampSwitchToTab()
    {
        Log::Comment(L"Test that switching to a tab index higher than the number of tabs just clamps to the last tab.");

        auto page = _commonSetup();
        VERIFY_IS_NOT_NULL(page);

        Log::Comment(L"Create a second tab");
        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 1 };
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(2u, page->_tabs.Size());

        Log::Comment(L"Create a third tab");
        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 2 };
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(3u, page->_tabs.Size());

        TestOnUIThread([&page]() {
            auto focusedTabIndexOpt{ page->_GetFocusedTabIndex() };
            VERIFY_IS_TRUE(focusedTabIndexOpt.has_value());
            VERIFY_ARE_EQUAL(2u, focusedTabIndexOpt.value());
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Switch to the first tab");
            page->_SelectTab(0);
        });

        TestOnUIThread([&page]() {
            auto focusedTabIndexOpt{ page->_GetFocusedTabIndex() };

            VERIFY_IS_TRUE(focusedTabIndexOpt.has_value());
            VERIFY_ARE_EQUAL(0u, focusedTabIndexOpt.value());
        });

        TestOnUIThread([&page]() {
            Log::Comment(L"Switch to the tab 6, which is greater than number of tabs. This should switch to the third tab");
            page->_SelectTab(6);
        });

        TestOnUIThread([&page]() {
            auto focusedTabIndexOpt{ page->_GetFocusedTabIndex() };
            VERIFY_IS_TRUE(focusedTabIndexOpt.has_value());
            VERIFY_ARE_EQUAL(2u, focusedTabIndexOpt.value());
        });
    }

    void TabTests::TestNewTabArgsOverrideProfileSettings()
    {
        Log::Comment(L"GH#20749: Settings from NewTerminalArgs should not be "
                     L"replaced with the profile's settings when the tab is initialized.");

        auto page = _commonSetup();
        VERIFY_IS_NOT_NULL(page);

        TestOnUIThread([&page]() {
            NewTerminalArgs newTerminalArgs{ 0 };
            newTerminalArgs.ColorScheme(L"Vintage");
            page->_OpenNewTab(newTerminalArgs);
        });
        VERIFY_ARE_EQUAL(2u, page->_tabs.Size());

        TestOnUIThread([&page, this]() {
            const auto& activeControl{ page->_GetActiveControl() };
            VERIFY_IS_NOT_NULL(activeControl);

            Log::Comment(L"The new tab should use the scheme from the args, not the profile");
            const auto core{ _contentManager->TryLookupCore(activeControl.ContentId()).Core() };
            VERIFY_IS_NOT_NULL(core);
            const til::color backgroundColor{ core.BackgroundColor() };
            VERIFY_ARE_EQUAL(til::color{ 0xff000000 }, backgroundColor);
        });
        Log::Comment(L"Sleep to let events propagate");
        Sleep(250);
    }
}
