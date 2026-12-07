// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"
#include "WorkspaceItemViewModel.h"
#include "Tab.h"

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        winrt::hstring _trimWhitespace(const winrt::hstring& text)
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

        FrameworkElement _findNamedDescendant(const DependencyObject& root, const std::wstring_view name)
        {
            if (!root)
            {
                return nullptr;
            }
            if (const auto element = root.try_as<FrameworkElement>(); element && element.Name() == name)
            {
                return element;
            }
            const auto count = VisualTreeHelper::GetChildrenCount(root);
            for (int32_t i = 0; i < count; ++i)
            {
                if (const auto found = _findNamedDescendant(VisualTreeHelper::GetChild(root, i), name))
                {
                    return found;
                }
            }
            return nullptr;
        }
    }

    void WorkspaceSidebar::_WorkspaceTitle_DoubleTapped(const IInspectable& sender, const Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            args.Handled(true);
            RenameRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_SurfaceTitle_DoubleTapped(const IInspectable& sender, const Input::DoubleTappedRoutedEventArgs& args)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            args.Handled(true);
            RenameSurfaceRequested.raise(*this, surface);
        }
    }

    bool WorkspaceSidebar::IsInlineRenaming() const noexcept
    {
        return _inlineRename.Active;
    }

    Controls::TextBox WorkspaceSidebar::ActiveInlineRenameTextBox() const noexcept
    {
        return _inlineRename.Active ? _inlineRename.TextBox : nullptr;
    }

    bool WorkspaceSidebar::_IsInlineRenamingRow(const TerminalApp::WorkspaceSidebarRow& row) const noexcept
    {
        if (!_inlineRename.Active || !row || row.Kind() != _inlineRename.Kind)
        {
            return false;
        }
        if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace)
        {
            return row.Workspace() && _inlineRename.Workspace &&
                   row.Workspace().WorkspaceId() == _inlineRename.Workspace.WorkspaceId();
        }
        if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface)
        {
            return row.Surface() && _inlineRename.Surface && row.Surface() == _inlineRename.Surface;
        }
        return false;
    }

    void WorkspaceSidebar::_ValidateInlineRenameTarget()
    {
        if (!_inlineRename.Active)
        {
            return;
        }
        for (uint32_t i = 0; i < _treeRows.Size(); ++i)
        {
            if (_IsInlineRenamingRow(_treeRows.GetAt(i)))
            {
                return;
            }
        }
        CancelInlineRename(false);
    }

    bool WorkspaceSidebar::BeginRenameWorkspace(const TerminalApp::WorkspaceItemViewModel& item)
    {
        if (!item)
        {
            return false;
        }
        if (_inlineRename.Active)
        {
            if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                _inlineRename.Workspace &&
                _inlineRename.Workspace.WorkspaceId() == item.WorkspaceId())
            {
                if (_inlineRename.TextBox)
                {
                    _inlineRename.TextBox.Focus(FocusState::Programmatic);
                    _inlineRename.TextBox.SelectAll();
                }
                return true;
            }
            CommitInlineRename(false);
        }
        if (!_layoutElementsReady || Visibility() != Visibility::Visible || _isWindowNarrow)
        {
            return false;
        }
        if (!_isExpanded)
        {
            IsExpanded(true);
        }

        const auto findRow = [&]() -> std::pair<TerminalApp::WorkspaceSidebarRow, uint32_t> {
            for (uint32_t i = 0; i < _treeRows.Size(); ++i)
            {
                const auto row = _treeRows.GetAt(i);
                if (row &&
                    row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace &&
                    row.Workspace() &&
                    row.Workspace().WorkspaceId() == item.WorkspaceId())
                {
                    return { row, i };
                }
            }
            return { nullptr, 0 };
        };

        auto [row, rowIndex] = findRow();
        if (!row)
        {
            RefreshTree();
            std::tie(row, rowIndex) = findRow();
        }
        if (!row)
        {
            return false;
        }
        return _BeginInlineRenameRow(row, rowIndex, item.Title());
    }

    bool WorkspaceSidebar::BeginRenameSurface(const TerminalApp::Tab& surface)
    {
        if (!surface)
        {
            return false;
        }
        if (_inlineRename.Active)
        {
            if (_inlineRename.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface &&
                _inlineRename.Surface &&
                _inlineRename.Surface == surface)
            {
                if (_inlineRename.TextBox)
                {
                    _inlineRename.TextBox.Focus(FocusState::Programmatic);
                    _inlineRename.TextBox.SelectAll();
                }
                return true;
            }
            CommitInlineRename(false);
        }
        if (!_layoutElementsReady || Visibility() != Visibility::Visible || _isWindowNarrow)
        {
            return false;
        }
        if (!_isExpanded)
        {
            IsExpanded(true);
        }

        const auto findRow = [&]() -> std::pair<TerminalApp::WorkspaceSidebarRow, uint32_t> {
            for (uint32_t i = 0; i < _treeRows.Size(); ++i)
            {
                const auto row = _treeRows.GetAt(i);
                if (row &&
                    row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Surface &&
                    row.Surface() == surface)
                {
                    return { row, i };
                }
            }
            return { nullptr, 0 };
        };

        auto [row, rowIndex] = findRow();
        if (!row && !_treeModel.FlatWorkspaceMode() && _workspaces)
        {
            for (const auto& ws : _workspaces)
            {
                uint32_t surfaceIdx{};
                if (ws && ws.Surfaces() && ws.Surfaces().IndexOf(surface, surfaceIdx))
                {
                    _treeModel.SetWorkspaceCollapsed(ws.WorkspaceId(), false);
                    RefreshTree();
                    std::tie(row, rowIndex) = findRow();
                    break;
                }
            }
        }
        if (!row)
        {
            return false;
        }
        return _BeginInlineRenameRow(row, rowIndex, surface.Title());
    }

    bool WorkspaceSidebar::_BeginInlineRenameRow(const TerminalApp::WorkspaceSidebarRow& row,
                                                 const uint32_t rowIndex,
                                                 const winrt::hstring& initialText)
    {
        const auto list = WorkspaceList();
        if (!list)
        {
            return false;
        }

        UpdateLayout();
        list.ScrollIntoView(row);
        list.UpdateLayout();

        auto container = list.ContainerFromItem(row).try_as<ListViewItem>();
        if (!container)
        {
            container = list.ContainerFromIndex(gsl::narrow_cast<int32_t>(rowIndex)).try_as<ListViewItem>();
        }
        if (!container)
        {
            return false;
        }

        const bool isWorkspace = row.Kind() == TerminalApp::WorkspaceSidebarRowKind::Workspace;
        const auto titleName = isWorkspace ? std::wstring_view{ L"WorkspaceRowTitleText" } : std::wstring_view{ L"SurfaceRowTitleText" };
        const auto textBoxName = isWorkspace ? std::wstring_view{ L"WorkspaceRowRenameTextBox" } : std::wstring_view{ L"SurfaceRowRenameTextBox" };
        const auto templateRoot = container.ContentTemplateRoot();
        const auto searchRoot = templateRoot ? templateRoot.as<DependencyObject>() : container.as<DependencyObject>();

        const auto titleElement = _findNamedDescendant(searchRoot, titleName);
        const auto textBoxElement = _findNamedDescendant(searchRoot, textBoxName);
        const auto textBox = textBoxElement ? textBoxElement.try_as<Controls::TextBox>() : nullptr;
        if (!titleElement || !textBox)
        {
            return false;
        }

        if (isWorkspace)
        {
            _SetWorkspaceItemHoverVisibility(templateRoot, Visibility::Collapsed);
        }
        else
        {
            _SetSurfaceItemHoverVisibility(templateRoot, Visibility::Collapsed);
        }

        _inlineRename.Active = true;
        _inlineRename.PressedEnter = false;
        _inlineRename.AwaitingInitialFocus = true;
        _inlineRename.RestoredCanDragItems = list.CanDragItems();
        ++_inlineRename.Generation;
        _inlineRename.Kind = row.Kind();
        _inlineRename.Workspace = row.Workspace();
        _inlineRename.Surface = row.Surface();
        _inlineRename.InitialText = initialText;
        _inlineRename.TitleElement = titleElement;
        _inlineRename.TextBox = textBox;

        list.CanDragItems(false);

        textBox.PlaceholderText(isWorkspace ? RS_(L"WorkspaceSidebar_RenameDialogPlaceholder") :
                                              RS_(L"WorkspaceSidebar_RenameSurfaceDialogPlaceholder"));
        Automation::AutomationProperties::SetName(textBox,
                                                  isWorkspace ? RS_(L"WorkspaceSidebar_RenameDialogTitle") :
                                                                RS_(L"WorkspaceSidebar_RenameSurfaceDialogTitle"));
        textBox.Text(initialText);

        titleElement.Visibility(Visibility::Collapsed);
        textBox.Visibility(Visibility::Visible);
        textBox.Focus(FocusState::Programmatic);
        textBox.SelectAll();

        // Re-assert focus on a low-priority tick so ContextMenu/MenuFlyout dismissal or
        // double-click PointerReleased cannot steal focus back to the underlying ListViewItem.
        if (const auto dispatcher = Dispatcher())
        {
            const auto weakThis = get_weak();
            const auto generation = _inlineRename.Generation;
            dispatcher.RunAsync(Windows::UI::Core::CoreDispatcherPriority::Low, [weakThis, generation]() {
                if (const auto self = weakThis.get();
                    self && self->_inlineRename.Active && self->_inlineRename.Generation == generation)
                {
                    self->_inlineRename.AwaitingInitialFocus = false;
                    if (const auto box = self->_inlineRename.TextBox; box && box.FocusState() == FocusState::Unfocused)
                    {
                        box.Focus(FocusState::Programmatic);
                        if (box.Text() == self->_inlineRename.InitialText)
                        {
                            box.SelectAll();
                        }
                    }
                }
            });
        }
        else
        {
            _inlineRename.AwaitingInitialFocus = false;
        }

        return true;
    }

    void WorkspaceSidebar::CommitInlineRename(const bool restoreFocus)
    {
        _EndInlineRename(true, restoreFocus);
    }

    void WorkspaceSidebar::CancelInlineRename(const bool restoreFocus)
    {
        _EndInlineRename(false, restoreFocus);
    }

    void WorkspaceSidebar::_EndInlineRename(const bool commit, const bool restoreFocus)
    {
        if (!_inlineRename.Active)
        {
            return;
        }

        auto state = std::exchange(_inlineRename, InlineRenameState{});
        _inlineRename.Generation = state.Generation + 1;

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
        if (_layoutElementsReady)
        {
            WorkspaceList().CanDragItems(state.RestoredCanDragItems);
        }

        if (commit)
        {
            const auto trimmed = _trimWhitespace(committedText);
            if (trimmed != _trimWhitespace(state.InitialText))
            {
                if (state.Kind == TerminalApp::WorkspaceSidebarRowKind::Workspace && state.Workspace)
                {
                    WorkspaceRenameCommitted.raise(state.Workspace, trimmed);
                }
                else if (state.Kind == TerminalApp::WorkspaceSidebarRowKind::Surface && state.Surface)
                {
                    SurfaceRenameCommitted.raise(state.Surface, trimmed);
                }
            }
        }

        if (restoreFocus)
        {
            InlineRenameEnded.raise();
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_DoubleTapped(const IInspectable&, const Input::DoubleTappedRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void WorkspaceSidebar::_InlineRenameTextBox_KeyDown(const IInspectable& sender, const Input::KeyRoutedEventArgs& args)
    {
        if (!_inlineRename.Active || sender.try_as<Controls::TextBox>() != _inlineRename.TextBox)
        {
            return;
        }
        _inlineRename.AwaitingInitialFocus = false;
        // Use Key() rather than OriginalKey() so active IME compositions (VirtualKey::ProcessKey)
        // commit/cancel cleanly without prematurely submitting or dismissing the inline editor.
        switch (args.Key())
        {
        case Windows::System::VirtualKey::Enter:
            _inlineRename.PressedEnter = true;
            args.Handled(true);
            break;
        case Windows::System::VirtualKey::Escape:
            args.Handled(true);
            CancelInlineRename(true);
            break;
        case Windows::System::VirtualKey::Left:
        case Windows::System::VirtualKey::Right:
        case Windows::System::VirtualKey::Up:
        case Windows::System::VirtualKey::Down:
        case Windows::System::VirtualKey::Home:
        case Windows::System::VirtualKey::End:
        case Windows::System::VirtualKey::Delete:
            args.Handled(true);
            break;
        default:
            break;
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_KeyUp(const IInspectable& sender, const Input::KeyRoutedEventArgs& args)
    {
        if (!_inlineRename.Active || sender.try_as<Controls::TextBox>() != _inlineRename.TextBox)
        {
            return;
        }
        if (args.Key() == Windows::System::VirtualKey::Enter && _inlineRename.PressedEnter)
        {
            _inlineRename.PressedEnter = false;
            args.Handled(true);
            CommitInlineRename(true);
        }
    }

    void WorkspaceSidebar::_InlineRenameTextBox_LostFocus(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (!_inlineRename.Active)
        {
            return;
        }
        const auto textBox = sender.try_as<Controls::TextBox>();
        if (!textBox || textBox != _inlineRename.TextBox)
        {
            return;
        }
        if (const auto flyout = textBox.ContextFlyout(); flyout && flyout.IsOpen())
        {
            return;
        }
        if (_inlineRename.AwaitingInitialFocus)
        {
            textBox.Focus(FocusState::Programmatic);
            if (textBox.Text() == _inlineRename.InitialText)
            {
                textBox.SelectAll();
            }
            return;
        }
        CommitInlineRename(false);
    }
}
