// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"

#include "TabRowControl.h"
#include "Utils.h"

using namespace winrt;
using namespace winrt::Microsoft::Terminal::Control;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Microsoft::Terminal;
using namespace winrt::Windows::Foundation::Collections;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Text;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace ::TerminalApp;

namespace winrt
{
    namespace MUX = Microsoft::UI::Xaml;
    namespace WUX = Windows::UI::Xaml;
    using IInspectable = Windows::Foundation::IInspectable;
    using VirtualKeyModifiers = Windows::System::VirtualKeyModifiers;
}

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        winrt::hstring _trimWorkspaceTitle(const winrt::hstring& text)
        {
            const std::wstring_view view{ text };
            const auto first = view.find_first_not_of(L" \t\r\n");
            if (first == std::wstring_view::npos)
            {
                return {};
            }
            const auto last = view.find_last_not_of(L" \t\r\n");
            return winrt::hstring{ view.substr(first, last - first + 1) };
        }

        DependencyObject _findNamedDescendant(const DependencyObject& root, const std::wstring_view name)
        {
            if (!root)
            {
                return nullptr;
            }
            if (const auto fe = root.try_as<FrameworkElement>(); fe && fe.Name() == name)
            {
                return root;
            }
            const auto count = VisualTreeHelper::GetChildrenCount(root);
            for (int32_t i = 0; i < count; ++i)
            {
                if (const auto match = _findNamedDescendant(VisualTreeHelper::GetChild(root, i), name))
                {
                    return match;
                }
            }
            return nullptr;
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRename_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                if (!_BeginInlineRenameSurfaceTab(tab))
                {
                    _WorkspaceRenameSurfaceRequested(nullptr, tab);
                }
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabSplit_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                _CommitInlineRenameSurfaceTab(false);
                _WorkspaceSplitSurfaceRequested(nullptr, tab);
            }
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabTitle_DoubleTapped(const IInspectable& sender, const WUX::Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto element = sender.try_as<FrameworkElement>())
        {
            if (const auto tab = element.Tag().try_as<TerminalApp::Tab>())
            {
                args.Handled(true);
                if (!_BeginInlineRenameSurfaceTab(tab))
                {
                    _WorkspaceRenameSurfaceRequested(nullptr, tab);
                }
            }
        }
    }

    bool TerminalPage::_IsInlineRenamingSurfaceTab() const noexcept
    {
        return _surfaceTabInlineRename.Active;
    }

    Controls::TextBox TerminalPage::_ActiveSurfaceTabInlineRenameTextBox() const noexcept
    {
        return _surfaceTabInlineRename.Active ? _surfaceTabInlineRename.TextBox : nullptr;
    }

    bool TerminalPage::_BeginInlineRenameSurfaceTab(const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return false;
        }
        if (_surfaceTabInlineRename.Active)
        {
            if (_surfaceTabInlineRename.Surface == surface)
            {
                if (_surfaceTabInlineRename.TextBox)
                {
                    _surfaceTabInlineRename.TextBox.Focus(FocusState::Programmatic);
                    _surfaceTabInlineRename.TextBox.SelectAll();
                }
                return true;
            }
            _CommitInlineRenameSurfaceTab(false);
        }
        if (!_SidebarController().Enabled ||
            !_workspaceSurfaceTabBar ||
            _workspaceSurfaceTabBar.Visibility() != Visibility::Visible ||
            !_workspaceSurfaceTabs)
        {
            return false;
        }

        const auto items = _workspaceSurfaceTabs.ItemsSource().try_as<Windows::Foundation::Collections::IVector<TerminalApp::Tab>>();
        uint32_t surfaceIndex{};
        if (!items || !items.IndexOf(surface, surfaceIndex))
        {
            return false;
        }

        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
        }

        _workspaceSurfaceTabBar.UpdateLayout();
        _workspaceSurfaceTabs.ScrollIntoView(surface);
        _workspaceSurfaceTabs.UpdateLayout();

        auto container = _workspaceSurfaceTabs.ContainerFromItem(surface).try_as<ListViewItem>();
        if (!container)
        {
            container = _workspaceSurfaceTabs.ContainerFromIndex(gsl::narrow_cast<int32_t>(surfaceIndex)).try_as<ListViewItem>();
        }
        if (!container)
        {
            return false;
        }

        const auto templateRoot = container.ContentTemplateRoot();
        const auto searchRoot = templateRoot ? templateRoot.as<DependencyObject>() : container.as<DependencyObject>();
        const auto titleElement = _findNamedDescendant(searchRoot, L"WorkspaceSurfaceTabTitleText").try_as<UIElement>();
        const auto textBox = _findNamedDescendant(searchRoot, L"WorkspaceSurfaceTabRenameTextBox").try_as<Controls::TextBox>();
        if (!titleElement || !textBox)
        {
            return false;
        }

        const auto initialTitle = surface.Title();
        _surfaceTabInlineRename.Active = true;
        _surfaceTabInlineRename.PressedEnter = false;
        _surfaceTabInlineRename.AwaitingInitialFocus = true;
        ++_surfaceTabInlineRename.Generation;
        _surfaceTabInlineRename.Surface = surface;
        _surfaceTabInlineRename.InitialText = initialTitle;
        _surfaceTabInlineRename.TitleElement = titleElement;
        _surfaceTabInlineRename.TextBox = textBox;

        textBox.PlaceholderText(RS_(L"WorkspaceSidebar_RenameSurfaceDialogPlaceholder"));
        Automation::AutomationProperties::SetName(textBox, RS_(L"WorkspaceSidebar_RenameSurfaceDialogTitle"));
        textBox.Text(initialTitle);

        titleElement.Visibility(Visibility::Collapsed);
        textBox.Visibility(Visibility::Visible);
        textBox.Focus(FocusState::Programmatic);
        textBox.SelectAll();

        // Re-assert focus on a low-priority tick so ContextMenu/MenuFlyout dismissal or
        // double-click PointerReleased cannot steal focus back to the ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            const auto generation = _surfaceTabInlineRename.Generation;
            dispatcher.RunAsync(CoreDispatcherPriority::Low, [weakThis, generation]() {
                if (const auto page = weakThis.get();
                    page && page->_surfaceTabInlineRename.Active && page->_surfaceTabInlineRename.Generation == generation)
                {
                    page->_surfaceTabInlineRename.AwaitingInitialFocus = false;
                    if (const auto box = page->_surfaceTabInlineRename.TextBox; box && box.FocusState() == FocusState::Unfocused)
                    {
                        box.Focus(FocusState::Programmatic);
                        if (box.Text() == page->_surfaceTabInlineRename.InitialText)
                        {
                            box.SelectAll();
                        }
                    }
                }
            });
        }
        else
        {
            _surfaceTabInlineRename.AwaitingInitialFocus = false;
        }

        return true;
    }

    void TerminalPage::_CommitInlineRenameSurfaceTab(const bool restoreFocus)
    {
        _EndInlineRenameSurfaceTab(true, restoreFocus);
    }

    void TerminalPage::_CancelInlineRenameSurfaceTab(const bool restoreFocus)
    {
        _EndInlineRenameSurfaceTab(false, restoreFocus);
    }

    void TerminalPage::_EndInlineRenameSurfaceTab(const bool commit, const bool restoreFocus)
    {
        if (!_surfaceTabInlineRename.Active)
        {
            return;
        }

        auto state = std::exchange(_surfaceTabInlineRename, SurfaceTabInlineRenameState{});
        _surfaceTabInlineRename.Generation = state.Generation + 1;

        winrt::hstring committedText;
        if (state.TextBox)
        {
            committedText = state.TextBox.Text();
            state.TextBox.Visibility(Visibility::Collapsed);
        }
        if (state.TitleElement)
        {
            state.TitleElement.Visibility(Visibility::Visible);
        }

        if (commit && state.Surface)
        {
            const auto trimmed = _trimWorkspaceTitle(committedText);
            if (trimmed != _trimWorkspaceTitle(state.InitialText))
            {
                _ApplySurfaceRename(state.Surface, trimmed);
            }
        }

        if (restoreFocus)
        {
            _FocusCurrentTab(true);
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_DoubleTapped(const IInspectable&, const WUX::Input::DoubleTappedRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_KeyDown(const IInspectable& sender, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (!_surfaceTabInlineRename.Active || sender.try_as<Controls::TextBox>() != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        _surfaceTabInlineRename.AwaitingInitialFocus = false;
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the inline editor.
        switch (args.Key())
        {
        case VirtualKey::Enter:
            _surfaceTabInlineRename.PressedEnter = true;
            args.Handled(true);
            break;
        case VirtualKey::Escape:
            args.Handled(true);
            _CancelInlineRenameSurfaceTab(true);
            break;
        case VirtualKey::Left:
        case VirtualKey::Right:
        case VirtualKey::Up:
        case VirtualKey::Down:
        case VirtualKey::Home:
        case VirtualKey::End:
        case VirtualKey::Delete:
            args.Handled(true);
            break;
        default:
            break;
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_KeyUp(const IInspectable& sender, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (!_surfaceTabInlineRename.Active || sender.try_as<Controls::TextBox>() != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        if (args.Key() == VirtualKey::Enter && _surfaceTabInlineRename.PressedEnter)
        {
            _surfaceTabInlineRename.PressedEnter = false;
            args.Handled(true);
            _CommitInlineRenameSurfaceTab(true);
        }
    }

    void TerminalPage::_WorkspaceSurfaceTabRenameTextBox_LostFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (!_surfaceTabInlineRename.Active)
        {
            return;
        }
        const auto textBox = sender.try_as<Controls::TextBox>();
        if (!textBox || textBox != _surfaceTabInlineRename.TextBox)
        {
            return;
        }
        if (const auto flyout = textBox.ContextFlyout(); flyout && flyout.IsOpen())
        {
            return;
        }
        if (_surfaceTabInlineRename.AwaitingInitialFocus)
        {
            textBox.Focus(FocusState::Programmatic);
            if (textBox.Text() == _surfaceTabInlineRename.InitialText)
            {
                textBox.SelectAll();
            }
            return;
        }
        _CommitInlineRenameSurfaceTab(false);
    }

    void TerminalPage::_OpenWorkspaceInputModal(std::wstring_view iconGlyph,
                                                const winrt::hstring& title,
                                                const winrt::hstring& subtitle,
                                                const winrt::hstring& fieldLabel,
                                                const winrt::hstring& placeholder,
                                                const winrt::hstring& initialText,
                                                const winrt::hstring& saveLabel,
                                                const winrt::hstring& cancelLabel,
                                                std::function<bool(const winrt::hstring&, winrt::hstring&)> submitHandler)
    {
        if (_usageOverlayOpen)
        {
            _SetUsageOverlayOpen(false);
        }

        if (_workspaceSidebar)
        {
            winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
        }
        _CommitInlineRenameSurfaceTab(false);
        if (!_workspaceInputOverlayLoaded)
        {
            FindName(L"WorkspaceInputOverlayRoot");
            _workspaceInputOverlayLoaded = true;
        }

        _workspaceInputOverlayOpen = true;
        _workspaceInputPressedEnter = false;
        _workspaceInputSubmitHandler = std::move(submitHandler);

        WorkspaceInputIcon().Glyph(winrt::hstring{ iconGlyph });
        WorkspaceInputTitleText().Text(title);
        WorkspaceInputSubtitleText().Text(subtitle);
        WorkspaceInputSubtitleText().Visibility(subtitle.empty() ? Visibility::Collapsed : Visibility::Visible);

        WorkspaceInputLabelText().Text(fieldLabel);
        WorkspaceInputLabelText().Visibility(fieldLabel.empty() ? Visibility::Collapsed : Visibility::Visible);

        WorkspaceInputErrorText().Text(L"");
        WorkspaceInputErrorText().Visibility(Visibility::Collapsed);

        WorkspaceInputSaveButton().Content(box_value(saveLabel));
        WorkspaceInputCancelButton().Content(box_value(cancelLabel));

        const auto box = WorkspaceInputTextBox();
        box.PlaceholderText(placeholder);
        Automation::AutomationProperties::SetName(box, fieldLabel.empty() ? placeholder : fieldLabel);
        box.Text(initialText);

        WorkspaceInputOverlayRoot().Visibility(Visibility::Visible);
        box.Focus(FocusState::Programmatic);
        box.SelectAll();

        // Re-assert focus on a low-priority UI tick so closing a ContextMenu/MenuFlyout
        // cannot steal keyboard focus back to the underlying ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            dispatcher.RunAsync(CoreDispatcherPriority::Low, [weakThis]() {
                if (const auto page = weakThis.get(); page && page->_workspaceInputOverlayOpen && page->_workspaceInputOverlayLoaded)
                {
                    const auto inputBox = page->WorkspaceInputTextBox();
                    inputBox.Focus(FocusState::Programmatic);
                    inputBox.SelectAll();
                }
            });
        }
    }

    void TerminalPage::_CloseWorkspaceInputModal(const bool restoreFocus)
    {
        _workspaceInputOverlayOpen = false;
        _workspaceInputPressedEnter = false;
        _workspaceInputSubmitHandler = nullptr;
        if (_workspaceInputOverlayLoaded)
        {
            WorkspaceInputErrorText().Text(L"");
            WorkspaceInputErrorText().Visibility(Visibility::Collapsed);
            WorkspaceInputOverlayRoot().Visibility(Visibility::Collapsed);
        }
        if (restoreFocus)
        {
            _FocusCurrentTab(true);
        }
    }

    void TerminalPage::_CommitWorkspaceInputModal()
    {
        if (!_workspaceInputOverlayOpen || !_workspaceInputOverlayLoaded)
        {
            return;
        }

        const auto text = WorkspaceInputTextBox().Text();
        winrt::hstring errorText{};
        if (_workspaceInputSubmitHandler && !_workspaceInputSubmitHandler(text, errorText))
        {
            WorkspaceInputErrorText().Text(errorText);
            WorkspaceInputErrorText().Visibility(errorText.empty() ? Visibility::Collapsed : Visibility::Visible);
            WorkspaceInputTextBox().Focus(FocusState::Programmatic);
            WorkspaceInputTextBox().SelectAll();
            return;
        }

        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_WorkspaceInputBackdrop_PointerPressed(const IInspectable&, const WUX::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_WorkspaceInputCard_PointerPressed(const IInspectable&, const WUX::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_WorkspaceInputOverlay_KeyDown(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Escape)
        {
            args.Handled(true);
            _CloseWorkspaceInputModal(true);
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_KeyDown(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the modal.
        if (args.Key() == VirtualKey::Enter)
        {
            _workspaceInputPressedEnter = true;
            args.Handled(true);
        }
        else if (args.Key() == VirtualKey::Escape)
        {
            _CloseWorkspaceInputModal(true);
            args.Handled(true);
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_KeyUp(const IInspectable&, const WUX::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Enter && _workspaceInputPressedEnter)
        {
            _workspaceInputPressedEnter = false;
            args.Handled(true);
            _CommitWorkspaceInputModal();
        }
    }

    void TerminalPage::_WorkspaceInputTextBox_TextChanged(const IInspectable&, const TextChangedEventArgs&)
    {
        if (_workspaceInputOverlayLoaded && WorkspaceInputErrorText().Visibility() == Visibility::Visible)
        {
            WorkspaceInputErrorText().Text(L"");
            WorkspaceInputErrorText().Visibility(Visibility::Collapsed);
        }
    }

    void TerminalPage::_WorkspaceInputSave_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _CommitWorkspaceInputModal();
    }

    void TerminalPage::_WorkspaceInputCancel_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _CloseWorkspaceInputModal(true);
    }

    void TerminalPage::_RenameWorkspace(TerminalApp::WorkspaceItemViewModel item)
    {
        if (!item)
        {
            return;
        }
        _CommitInlineRenameSurfaceTab(false);
        if (_workspaceSidebar && _SidebarController().Enabled)
        {
            const auto sidebar = winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar);
            const auto wasExpanded = sidebar->IsExpanded();
            if (sidebar->BeginRenameWorkspace(item))
            {
                if (wasExpanded != sidebar->IsExpanded())
                {
                    _UpdateWorkspaceTitleBar();
                }
                return;
            }
        }
        const auto initialTitle = item.Title();
        const auto weakThis = get_weak();
        _OpenWorkspaceInputModal(
            L"\xE8AC",
            RS_(L"WorkspaceSidebar_RenameDialogTitle"),
            RS_(L"WorkspaceSidebar_RenameDialogHint"),
            {},
            RS_(L"WorkspaceSidebar_RenameDialogPlaceholder"),
            initialTitle,
            RS_(L"WorkspaceSidebar_RenameDialogSave"),
            RS_(L"WorkspaceSidebar_RenameDialogCancel"),
            [weakThis, item, initialTitle](const winrt::hstring& newTitle, winrt::hstring&) {
                if (const auto page = weakThis.get())
                {
                    const auto trimmed = _trimWorkspaceTitle(newTitle);
                    if (trimmed != _trimWorkspaceTitle(initialTitle))
                    {
                        page->_ApplyWorkspaceRename(item, trimmed);
                    }
                }
                return true;
            });
    }
}
