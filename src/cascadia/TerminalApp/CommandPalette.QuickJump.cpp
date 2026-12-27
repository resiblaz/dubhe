// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "CommandPalette.h"
#include "CommandPaletteItems.h"

using namespace winrt;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::Terminal::Settings::Model;

namespace winrt::TerminalApp::implementation
{
    namespace
    {
        constexpr std::array<std::wstring_view, 3> ranges{ L"24h", L"7d", L"30d" };

        using Color = Windows::UI::Color;
        using Brush = Media::SolidColorBrush;
        constexpr Color blue{ 255, 142, 190, 255 };
        constexpr Color purple{ 255, 184, 159, 255 };
        constexpr Color mint{ 255, 105, 220, 182 };
        constexpr Color amber{ 255, 245, 189, 114 };
        constexpr Color red{ 255, 255, 138, 138 };
        constexpr Color muted{ 255, 154, 167, 191 };

        Color providerColor(const std::wstring_view name) noexcept
        {
            if (name == L"codex")
            {
                return mint;
            }
            if (name == L"claude")
            {
                return { 255, 243, 161, 119 };
            }
            return name == L"dsh" ? purple : blue;
        }

        TextBlock label(const hstring& text, double size, Color color = muted)
        {
            TextBlock block;
            block.Text(text);
            block.FontSize(size);
            block.Foreground(Brush{ color });
            block.VerticalAlignment(VerticalAlignment::Center);
            block.TextTrimming(TextTrimming::CharacterEllipsis);
            return block;
        }

        FontIcon symbol(const hstring& glyph, double size)
        {
            FontIcon icon;
            icon.FontFamily(Media::FontFamily{ L"Segoe Fluent Icons, Segoe MDL2 Assets" });
            icon.Glyph(glyph);
            icon.FontSize(size);
            return icon;
        }

        void column(const Grid& grid, double width = 1, GridUnitType unit = GridUnitType::Star)
        {
            ColumnDefinition col;
            col.Width(GridLengthHelper::FromValueAndType(width, unit));
            grid.ColumnDefinitions().Append(col);
        }

        void selectButton(const Panel& panel, const uint32_t selected, const bool period = false)
        {
            const auto children = panel.Children();
            for (uint32_t i = 0; i < children.Size(); ++i)
            {
                const auto button = children.GetAt(i).as<Primitives::ToggleButton>();
                const bool active = i == selected;
                button.IsChecked(active);
                button.Foreground(Brush{ active ? Color{ 255, 200, 221, 255 } : muted });
                button.Background(Brush{ !active ? Color{} : period ? Color{ 255, 48, 58, 76 } : Color{ 255, 30, 52, 84 } });
                button.BorderBrush(Brush{ !active ? Color{} : period ? Color{ 255, 62, 73, 94 } : Color{ 255, 54, 86, 135 } });
            }
        }

        const JumpEntry* jumpEntry(const winrt::TerminalApp::FilteredCommand& row)
        {
            if (row && row.Item().Type() == PaletteItemType::QuickJump)
            {
                return &winrt::get_self<QuickJumpItem>(row.Item())->Entry;
            }
            return nullptr;
        }

        // Keep only short-lived identities in this window, never commands, tabs
        // or references to history records. Resolve them against each fresh list.
        hstring jumpKey(const winrt::TerminalApp::FilteredCommand& row)
        {
            if (const auto entry = jumpEntry(row))
            {
                if (entry->Scope == JumpScope::History)
                {
                    return {};
                }
            const auto identity = entry->Identity.empty() ? entry->Name + L"\n" + entry->Subtitle : entry->Identity;
            return to_hstring(static_cast<int>(entry->Scope)) + L":" + identity;
            }
            return winrt::get_self<ActionPaletteItem>(row.Item())->Command().ID();
        }
    }

    hstring FilteredCommand::JumpGlyph() const
    {
        if (_Item.Type() == PaletteItemType::QuickJump)
        {
            const auto& entry = winrt::get_self<QuickJumpItem>(_Item)->Entry;
            if (entry.Scope == JumpScope::Terminals)
            {
                return L"\xE756";
            }
            if (entry.PreviousDirectory)
            {
                return L"\xE72B";
            }
            if (entry.Directory)
            {
                return entry.Favorite ? L"\xE735" : L"\xE8B7";
            }
            return entry.Icon;
        }
        if (_Item.Type() != PaletteItemType::Action)
        {
            return L"\xE756";
        }
        const auto cmd = winrt::get_self<ActionPaletteItem>(_Item)->Command();
        if (cmd.HasNestedCommands())
        {
            return L"\xE8B3";
        }
        const auto id = cmd.ID();
        if (id == L"Terminal.OpenSettingsUI")
        {
            return L"\xE713";
        }
        if (id == L"Terminal.OpenWorkspaceNotificationCenter" || id == L"Terminal.FocusLatestNotification")
        {
            return L"\xEA8F";
        }
        if (cmd.ActionAndArgs().Action() == ShortcutAction::SplitPane)
        {
            return L"\xE7C4";
        }
        const auto glyph = _Item.Icon();
        return glyph.size() == 1 ? glyph : hstring{ L"\xE945" };
    }

    Color FilteredCommand::JumpAccent() const
    {
        if (_Item.Type() != PaletteItemType::QuickJump)
        {
            return JumpGlyph() == L"\xEA8F" ? amber : purple;
        }
        const auto& entry = winrt::get_self<QuickJumpItem>(_Item)->Entry;
        if (entry.AgentPreset)
        {
            return providerColor(entry.Provider);
        }
        switch (entry.Scope)
        {
        case JumpScope::Usage:
            return providerColor(entry.Provider);
        case JumpScope::Terminals:
            return mint;
        case JumpScope::Directories:
            return entry.PreviousDirectory ? purple : amber;
        case JumpScope::History:
            return !entry.Provider.empty() ? providerColor(entry.Provider) : purple;
        default:
            return blue;
        }
    }

    void FilteredCommand::SetJumpQuickKey(winrt::hstring key)
    {
        if (_jumpQuickKey != key)
        {
            _jumpQuickKey = std::move(key);
            PropertyChanged.raise(*this, Windows::UI::Xaml::Data::PropertyChangedEventArgs{ L"JumpBadge" });
        }
    }

    hstring FilteredCommand::JumpBadge() const
    {
        if (!_jumpQuickKey.empty())
        {
            return _jumpQuickKey;
        }
        if (_Item.Type() == PaletteItemType::QuickJump)
        {
            const auto& entry = winrt::get_self<QuickJumpItem>(_Item)->Entry;
            if (entry.Scope == JumpScope::Terminals && !entry.Hint.empty() && entry.Hint[0] >= L'0' && entry.Hint[0] <= L'9')
            {
                return L":" + entry.Hint;
            }
            if (entry.Hint.empty())
            {
                switch (entry.Scope)
                {
                case JumpScope::Workspaces:
                    return RS_(L"QuickJumpWorkspaces");
                case JumpScope::Usage:
                    return RS_(L"UsageOverlay_Title");
                case JumpScope::History:
                    return RS_(L"QuickJumpHistory");
                case JumpScope::Terminals:
                    return RS_(L"QuickJumpTerminals");
                default:
                    return {};
                }
            }
        }
        const auto chord = _Item.KeyChordText();
        if (_Item.Type() != PaletteItemType::Action || chord.empty())
        {
            return chord;
        }
        // The action map serializes chords for settings.json (e.g. ctrl+comma).
        // Format the visible badge without changing the user's binding.
        std::wstring_view remaining{ chord };
        std::wstring display;
        while (!remaining.empty())
        {
            const auto end = remaining.find(L'+');
            const auto part = remaining.substr(0, end);
            if (part == L"comma")
            {
                display.push_back(L',');
            }
            else if (part == L"period")
            {
                display.push_back(L'.');
            }
            else if (!part.empty())
            {
                display.push_back(static_cast<wchar_t>(std::towupper(part.front())));
                display.append(part.substr(1));
            }
            if (end == std::wstring_view::npos)
            {
                break;
            }
            display.push_back(L'+');
            remaining.remove_prefix(end + 1);
        }
        return hstring{ display };
    }

    TextBox CommandPalette::_searchBox()
    {
        return _currentMode == CommandPaletteMode::QuickJumpMode ? _jumpSearchBox() : _standardSearchBox();
    }

    void CommandPalette::_setupQuickJump(const bool enabled)
    {
        _clearQuickJumpChain();
        _jumpItems.clear();
        const bool dedicated = _jumpDirectoriesOnly || _jumpAgentsOnly;
        _jumpScope = _jumpDirectoriesOnly ? JumpScope::Directories : (_jumpAgentsOnly ? JumpScope::Actions : JumpScope::All);
        _jumpRange = ranges[0];
        _jumpShowPreview = false;
        _jumpCanClearAndCd = false;
        // Span the sidebar as well as the terminal, then restore the original
        // bounds before entering action search, command line or the tab switcher.
        Grid::SetColumn(*this, enabled ? 0 : 1);
        Grid::SetColumnSpan(*this, enabled ? 2 : 1);
        Grid::SetColumn(_backdrop(), enabled ? 0 : 1);
        Grid::SetColumnSpan(_backdrop(), enabled ? 3 : 1);
        Grid::SetRowSpan(_backdrop(), enabled ? 2 : 1);
        _backdrop().RequestedTheme(enabled ? ElementTheme::Dark : ElementTheme::Default);
        VisualStateManager::GoToState(*this, enabled ? L"QuickJumpPalette" : L"StandardPalette", false);
        _jumpScopeBar().Visibility(enabled && !dedicated ? Visibility::Visible : Visibility::Collapsed);
        _jumpDirHeaderBar().Visibility(enabled && dedicated ? Visibility::Visible : Visibility::Collapsed);
        _jumpDirModeChip().Visibility(enabled && dedicated ? Visibility::Visible : Visibility::Collapsed);
        _jumpPreview().Visibility(Visibility::Collapsed);
        _noMatchesText().Visibility(Visibility::Collapsed);
        _filteredActionsView().Visibility(Visibility::Visible);
        if (!enabled)
        {
            _jumpDirectoriesOnly = false;
            _jumpAgentsOnly = false;
            _backdrop().ClearValue(FrameworkElement::MaxWidthProperty());
            _backdrop().ClearValue(FrameworkElement::MaxHeightProperty());
            return;
        }
        if (_jumpDirectoriesOnly)
        {
            _jumpDirModeChipText().Text(RS_(L"QuickJumpDirChip"));
            _jumpQuickBookmarkBtn().Content(box_value(L"\u2605 " + RS_(L"QuickJumpBookmarkCurrent") + L"  Ctrl+D"));
        }
        else if (_jumpAgentsOnly)
        {
            _jumpDirModeChipText().Text(RS_(L"QuickJumpAgentChip"));
            _jumpQuickBookmarkBtn().Content(box_value(L"\uFF0B " + RS_(L"QuickJumpAgentNewBtn") + L"  Ctrl+N"));
        }

        if (_jumpScopes().Children().Size() == 0)
        {
            const auto style = Resources().Lookup(box_value(L"JumpSegment")).as<Windows::UI::Xaml::Style>();
            const auto add = [&](const Panel& panel, const hstring& name, const hstring& glyph, int tag) {
                Primitives::ToggleButton button;
                button.Style(style);
                button.Tag(box_value(tag));
                Automation::AutomationProperties::SetName(button, name);
                ToolTipService::SetToolTip(button, box_value(name));
                if (glyph.empty())
                {
                    button.Content(box_value(name));
                    button.FontFamily(Media::FontFamily{ L"Consolas" });
                    button.MinWidth(36);
                    button.FontSize(11.5);
                }
                else
                {
                    column(_jumpScopes());
                    Grid::SetColumn(button, tag);
                    StackPanel content;
                    content.Orientation(Orientation::Horizontal);
                    content.Spacing(7);
                    content.Children().Append(symbol(glyph, 13));
                    TextBlock text;
                    text.Text(name);
                    text.VerticalAlignment(VerticalAlignment::Center);
                    content.Children().Append(text);
                    button.Content(content);
                }
                button.Click({ get_weak(), &CommandPalette::_quickJumpClick });
                panel.Children().Append(button);
            };
            const std::array<hstring, static_cast<size_t>(JumpScope::Count)> labels{
                RS_(L"QuickJumpAll"), RS_(L"QuickJumpActions"), RS_(L"QuickJumpWorkspaces"),
                RS_(L"QuickJumpTerminals"), RS_(L"QuickJumpDirectories"), RS_(L"UsageOverlay_Title"), RS_(L"QuickJumpHistory")
            };
            constexpr std::array glyphs{ L"\xECA5", L"\xE945", L"\xE7F4", L"\xE756", L"\xE8B7", L"\xE9D9", L"\xE81C" };
            int index = 0;
            for (const auto& name : labels)
            {
                add(_jumpScopes(), name, glyphs[index], index);
                ++index;
            }
            for (const auto range : ranges)
            {
                add(_jumpPeriods(), hstring{ range }, {}, index++);
            }

            const auto keys = _jumpKeys().Children();
            const auto key = [&](const hstring& value) {
                Border cap;
                cap.Style(Resources().Lookup(box_value(L"JumpKey")).as<Windows::UI::Xaml::Style>());
                cap.Child(label(value, 11, { 255, 191, 203, 223 }));
                keys.Append(cap);
            };
            const auto hint = [&](const hstring& value) {
                const auto text = label(value, 12);
                text.Margin({ 0, 0, 10, 0 });
                keys.Append(text);
            };
            _jumpSplitPane().Content(box_value(L"Alt ↵  " + RS_(L"QuickJumpSplitShort")));
            _jumpNewTab().Content(box_value(L"Ctrl ↵  " + RS_(L"QuickJumpOpenTab")));
            _jumpNewWorkspace().Content(box_value(L"Shift ↵  " + RS_(L"QuickJumpOpenWork")));
            _jumpCopyCd().Content(box_value(L"Ctrl+C  " + RS_(L"QuickJumpCopyCdShort")));
            if (const auto actionBar = _jumpOpen().Parent().try_as<StackPanel>(); actionBar && !_jumpChainActionBtn)
            {
                Button chainBtn;
                chainBtn.Style(Resources().Lookup(box_value(L"JumpButton")).as<Windows::UI::Xaml::Style>());
                chainBtn.Foreground(Brush{ Color{ 255, 233, 221, 255 } });
                chainBtn.Background(Brush{ Color{ 44, 184, 159, 255 } });
                chainBtn.BorderBrush(Brush{ Color{ 122, 184, 159, 255 } });
                chainBtn.Visibility(Visibility::Collapsed);
                chainBtn.Click({ get_weak(), &CommandPalette::_quickJumpClick });
                const auto insertAt = actionBar.Children().Size() > 0 ? actionBar.Children().Size() - 1 : 0u;
                actionBar.Children().InsertAt(insertAt, chainBtn);
                _jumpChainActionBtn = chainBtn;
            }
            key(L"↑");
            key(L"↓");
            hint(RS_(L"QuickJumpSelect"));
            key(L"Tab");
            hint(RS_(L"QuickJumpFilter"));
            key(L"Esc");
            hint(RS_(L"QuickJumpDismiss"));
            Automation::AutomationProperties::SetName(_jumpDensity(), RS_(L"QuickJumpCompact"));
            ToolTipService::SetToolTip(_jumpDensity(), box_value(RS_(L"QuickJumpCompact")));
            Automation::AutomationProperties::SetName(_jumpClose(), RS_(L"QuickJumpDismiss"));

            _backdrop().SizeChanged([weak = get_weak()](auto&&, const auto& e) {
                if (const auto self = weak.get(); self && self->_currentMode == CommandPaletteMode::QuickJumpMode)
                {
                    self->_layoutQuickJump(e.NewSize().Width, e.NewSize().Height);
                }
            });
        }
        _backdrop().MaxHeight(_jumpCompact ? 540 : 616);
        _backdrop().MaxWidth(_jumpCompact ? 815 : 930);
        _layoutQuickJump(_backdrop().ActualWidth(), _backdrop().ActualHeight());
        if (QuickJumpSource)
        {
            for (auto& entry : QuickJumpSource())
            {
                _jumpItems.emplace_back(winrt::make<FilteredCommand>(winrt::make<QuickJumpItem>(std::move(entry))));
            }
        }
    }

    void CommandPalette::_layoutQuickJump(const double width, const double height)
    {
        _jumpWidth = width;
        _jumpNarrow = width < 670;
        const bool compact = _jumpCompact || height < 575;
        const auto rowHeight = compact ? 44.0 : 56.0;
        if (_jumpRowHeight != rowHeight)
        {
            _jumpRowHeight = rowHeight;
            for (const auto& item : _filteredActions)
            {
                winrt::get_self<FilteredCommand>(item)->JumpRowHeight(rowHeight);
            }
        }
        _jumpSearchRow().Margin(compact ? Thickness{ 13, 12, 13, 9 } : Thickness{ 17, 16, 17, 13 });
        _jumpSearchRow().Height(compact ? 45 : 52);
        _jumpDensity().Visibility(width < 500 ? Visibility::Collapsed : Visibility::Visible);
        _jumpDensityGlyph().Glyph(_jumpCompact ? L"\xE740" : L"\xE73F");
        _jumpScopeBar().Padding(compact ? Thickness{ 13, 0, 13, 10 } : Thickness{ 17, 0, 17, 14 });
        _jumpDirHeaderBar().Padding(compact ? Thickness{ 13, 0, 13, 9 } : Thickness{ 17, 0, 17, 12 });
        _jumpDirHeaderHint().Visibility(width < 600 ? Visibility::Collapsed : Visibility::Visible);
        // Keep short labels in narrow windows. Longer translations switch to
        // the icon with its accessible name and tooltip.
        const auto iconOnly = width < 340 || (width < 595 && RS_(L"QuickJumpWorkspaces").size() > 5);
        for (const auto& child : _jumpScopes().Children())
        {
            const auto button = child.as<Primitives::ToggleButton>();
            const auto content = button.Content().as<StackPanel>();
            const auto caption = content.Children().GetAt(1).as<TextBlock>();
            content.Children().GetAt(0).Visibility(width >= 750 || iconOnly ? Visibility::Visible : Visibility::Collapsed);
            caption.Visibility(iconOnly ? Visibility::Collapsed : Visibility::Visible);
            button.Padding(width < 600 ? Thickness{ 2, 0, 2, 0 } : Thickness{ 7, 1, 7, 1 });
            button.FontSize(width < 480 ? 11 : 12.5);
        }
        _jumpPreview().Width(_jumpNarrow ? std::numeric_limits<double>::quiet_NaN() : width * 0.47);
        Grid::SetColumn(_jumpPreview(), _jumpNarrow ? 0 : 1);
        _jumpPreview().Margin(_jumpNarrow ? Thickness{ 12, 10, 12, 10 } : Thickness{ 2, 12, 15, 13 });
        _jumpPreview().Padding(compact || width < 800 ? Thickness{ 14, 12, 14, 12 } : Thickness{ 20, 17, 20, 17 });
        _jumpChart().Height(compact ? 60 : 77);
        _jumpMetrics().Margin({ 0, compact ? 8.0 : 13.0, 0, 0 });
        _jumpMetrics().Padding({ 0, compact ? 5.0 : 10.0, 0, 0 });
        _jumpMetrics().Spacing(compact ? 0.0 : 2.0);
        _jumpFooter().Padding(_jumpNarrow ? Thickness{ 8, 6, 8, 6 } : Thickness{ 18, 9, 16, 9 });
        RefreshQuickJumpPreview();
    }

    void CommandPalette::AppendQuickJumpHistory(std::vector<JumpEntry> entries)
    {
        if (_currentMode != CommandPaletteMode::QuickJumpMode || Visibility() != Visibility::Visible || entries.empty())
        {
            return;
        }
        for (auto& entry : entries)
        {
            _jumpItems.emplace_back(winrt::make<FilteredCommand>(winrt::make<QuickJumpItem>(std::move(entry))));
        }
        const auto query = JumpQuery::Parse(_getTrimmedInput(), _jumpScope, _jumpRange);
        if (_nestedActionStack.Size() || (query.Scope != JumpScope::History && (query.Scope != JumpScope::All || query.Text.empty())))
        {
            return;
        }
        const auto selected = _filteredActionsView().SelectedItem();
        _filterTextChanged(nullptr, nullptr);
        if (selected)
        {
            _filteredActionsView().SelectedItem(selected);
        }
    }

    void CommandPalette::_selectQuickJumpScope(const JumpScope scope)
    {
        _jumpScope = scope;
        _jumpShowPreview = false;
        const auto text = _getTrimmedInput();
        if (!text.empty() && std::wstring_view{ L">@#/?~" }.find(text.front()) != std::wstring_view::npos)
        {
            _searchBox().Text(hstring{ text.substr(1) });
            _searchBox().Select(_searchBox().Text().size(), 0);
        }
        _filterTextChanged(nullptr, nullptr);
        _searchBox().Focus(FocusState::Programmatic);
    }

    void CommandPalette::_quickJumpClick(const IInspectable& sender, const RoutedEventArgs&)
    {
        const auto row = _filteredActionsView().SelectedItem().try_as<winrt::TerminalApp::FilteredCommand>();
        if (sender == _jumpClose())
        {
            _dismissPalette();
        }
        else if (sender == _jumpDensity())
        {
            _jumpCompact = !_jumpCompact;
            _backdrop().MaxWidth(_jumpCompact ? 815 : 930);
            _backdrop().MaxHeight(_jumpCompact ? 540 : 616);
            _layoutQuickJump(_backdrop().ActualWidth(), _backdrop().ActualHeight());
            _searchBox().Focus(FocusState::Programmatic);
        }
        else if (sender == _jumpPeek())
        {
            _jumpShowPreview = !_jumpShowPreview;
            RefreshQuickJumpPreview();
            _searchBox().Focus(FocusState::Programmatic);
        }
        else if (sender == _jumpQuickBookmarkBtn())
        {
            if (_jumpChainMode != JumpChainMode::None)
            {
                _exitQuickJumpChain();
            }
            else if (_jumpAgentsOnly)
            {
                if (QuickJumpNewAgentPreset)
                {
                    const auto create = QuickJumpNewAgentPreset;
                    _close();
                    create();
                }
            }
            else
            {
                _quickJumpBookmarkCurrent();
            }
        }
        else if (_jumpChainActionBtn && sender == _jumpChainActionBtn)
        {
            if (_jumpChainMode == JumpChainMode::None && row)
            {
                if (_jumpDirectoriesOnly)
                {
                    _launchRememberedAgentForDirectory(row);
                }
                else if (_jumpAgentsOnly)
                {
                    _enterQuickJumpChain(row);
                }
            }
        }
        else if (sender == _jumpSplitPane())
        {
            _invokeQuickJump(row, _jumpCanClearAndCd ? JumpIntent::ClearAndJump : JumpIntent::SplitPane);
        }
        else if (sender == _jumpCopyCd())
        {
            _invokeQuickJump(row, JumpIntent::CopyCommand);
        }
        else if (sender == _jumpNewTab() || sender == _jumpNewWorkspace())
        {
            _invokeQuickJump(row, sender == _jumpNewTab() ? JumpIntent::NewTab : JumpIntent::NewWorkspace);
        }
        else if (sender == _jumpOpen())
        {
            _dispatchCommand(row);
        }
        else if (sender == _jumpEdit() || sender == _jumpRemove())
        {
            _invokeQuickJump(row, sender == _jumpEdit() ? JumpIntent::Edit : JumpIntent::Remove);
        }
        else if (const auto button = sender.try_as<Button>())
        {
            const auto provider = unbox_value<hstring>(button.Tag());
            _jumpScope = JumpScope::Usage;
            _searchBox().Text(provider);
            _searchBox().SelectAll();
            _searchBox().Focus(FocusState::Programmatic);
        }
        else
        {
            const auto tag = unbox_value<int>(sender.as<FrameworkElement>().Tag());
            constexpr int count = static_cast<int>(JumpScope::Count);
            if (tag < count)
            {
                _selectQuickJumpScope(static_cast<JumpScope>(tag));
            }
            else
            {
                const auto parsed = JumpQuery::Parse(_getTrimmedInput(), _jumpScope, _jumpRange);
                _jumpRange = ranges.at(tag - count);
                if (parsed.Scope == JumpScope::Usage)
                {
                    _jumpScope = JumpScope::Usage;
                    _searchBox().Text(hstring{ parsed.Text });
                    _searchBox().Select(_searchBox().Text().size(), 0);
                }
                RefreshQuickJumpPreview();
                _searchBox().Focus(FocusState::Programmatic);
            }
        }
    }

    void CommandPalette::_collectQuickJump(std::vector<winrt::TerminalApp::FilteredCommand>& results)
    {
        const auto nested = _nestedActionStack.Size() != 0;
        const auto rawInput = _getTrimmedInput();
        JumpQuery parsed = JumpQuery::Parse(rawInput, _jumpScope, _jumpRange);
        const bool showChainAgents = !nested && _jumpChainMode == JumpChainMode::DirToAgent;
        const bool showChainDirs = !nested && _jumpChainMode == JumpChainMode::AgentToDir;
        const bool listDirsOnly = (!nested && _jumpDirectoriesOnly && _jumpChainMode == JumpChainMode::None) || showChainDirs;
        const bool listAgentsOnly = (!nested && _jumpAgentsOnly && _jumpChainMode == JumpChainMode::None) || showChainAgents;

        if (listDirsOnly)
        {
            std::wstring_view trimmed{ rawInput };
            if (!showChainDirs && !trimmed.empty() && trimmed.front() == L'/')
            {
                trimmed.remove_prefix(1);
                const auto start = trimmed.find_first_not_of(L" \t");
                trimmed = start == std::wstring_view::npos ? std::wstring_view{} : trimmed.substr(start);
            }
            parsed.Scope = JumpScope::Directories;
            parsed.Text = std::wstring{ trimmed };
        }
        else if (listAgentsOnly)
        {
            parsed.Scope = JumpScope::Actions;
            parsed.Text = rawInput;
        }
        const auto scope = nested ? JumpScope::Actions : parsed.Scope;
        const bool dedicated = _jumpDirectoriesOnly || _jumpAgentsOnly;
        _jumpRange = parsed.Range;
        _jumpScopeBar().Visibility(nested || dedicated ? Visibility::Collapsed : Visibility::Visible);
        _jumpDirHeaderBar().Visibility(!nested && dedicated ? Visibility::Visible : Visibility::Collapsed);
        selectButton(_jumpScopes(), static_cast<uint32_t>(scope));
        NoMatchesText(scope == JumpScope::History && parsed.Text.empty() ? RS_(L"QuickJumpNoHistory") : RS_(L"CommandPalette_NoMatchesText/Text"));
        const hstring text{ (scope == JumpScope::Actions || scope == JumpScope::All) && parsed.Text == L"分屏" ? L"split" : parsed.Text };
        const auto pattern = std::make_shared<fzf::matcher::Pattern>(fzf::matcher::ParsePattern(text));
        const auto append = [&](const winrt::TerminalApp::FilteredCommand& row, const hstring& alias = {}) {
            auto impl = winrt::get_self<FilteredCommand>(row);
            impl->UpdateFilter(pattern);
            impl->JumpGroup({});
            impl->JumpGroupGlyph(L"\xE721");
            impl->JumpRowHeight(_jumpRowHeight);
            impl->SetJumpQuickKey({});
            if (!text.empty())
            {
                if (const auto entry = jumpEntry(row))
                {
                    if (til::equals_insensitive_ascii(text, entry->Name) || til::equals_insensitive_ascii(text, entry->Hint))
                    {
                        impl->Weight(INT_MAX);
                    }
                    else if (!entry->Keywords.empty())
                    {
                        if (const auto match = fzf::matcher::Match(entry->Keywords, *pattern))
                        {
                            impl->Weight(std::max(row.Weight(), match->Score));
                        }
                    }
                }
                else if (!alias.empty())
                {
                    if (const auto match = fzf::matcher::Match(alias, *pattern))
                    {
                        impl->Weight(std::max(row.Weight(), match->Score));
                    }
                }
            }
            if (text.empty() || row.Weight() > 0)
            {
                results.emplace_back(row);
            }
        };

        if (!nested)
        {
            for (const auto& row : _jumpItems)
            {
                const auto entry = jumpEntry(row);
                if (listAgentsOnly)
                {
                    if (entry->AgentPreset)
                    {
                        append(row);
                    }
                    continue;
                }
                if (showChainDirs)
                {
                    if (entry->Directory && !entry->DirectoryPath.empty())
                    {
                        append(row);
                    }
                    continue;
                }
                const auto itemScope = entry->Scope;
                if (entry->PreviousDirectory && !_jumpDirectoriesOnly)
                {
                    continue;
                }
                // Do not show private session titles or notifications on the default landing screen.
                if (scope == itemScope || (scope == JumpScope::All && (itemScope != JumpScope::History || !text.empty())))
                {
                    append(row);
                }
            }
        }

        if (!listAgentsOnly && !showChainDirs && (scope == JumpScope::All || scope == JumpScope::Actions))
        {
            for (const auto& action : nested ? _currentNestedCommands : _allCommands)
            {
                // Keep the standard action dispatch and nested command navigation.
                const auto command = winrt::get_self<ActionPaletteItem>(action.Item())->Command();
                if (!command.HasNestedCommands() &&
                    (command.ActionAndArgs().Action() == ShortcutAction::ToggleCommandPalette ||
                     command.ActionAndArgs().Action() == ShortcutAction::SwitchToWorkspaceConclusion))
                {
                    continue;
                }
                // Localized descriptions for the common actions. Keep the original
                // command and English search alias, including user key bindings.
                if (!nested && !command.HasName() && !command.HasNestedCommands())
                {
                    const auto id = command.ID();
                    if (const auto cached = _jumpLabels.find(id); cached != _jumpLabels.end())
                    {
                        append(cached->second, action.Item().Subtitle());
                        continue;
                    }
                    const auto title = id == L"Terminal.SplitPaneRight" ? RS_(L"SplitPaneRightText") :
                                       id == L"Terminal.SplitPaneLeft" ? RS_(L"SplitPaneLeftText") :
                                       id == L"Terminal.SplitPaneUp" ? RS_(L"SplitPaneUpText") :
                                       id == L"Terminal.SplitPaneDown" ? RS_(L"SplitPaneDownText") : hstring{};
                    const auto description = !title.empty() ? RS_(L"QuickJumpSplitDescription") :
                                             id == L"Terminal.OpenSettingsUI" ? RS_(L"QuickJumpSettingsDescription") :
                                             id == L"Terminal.OpenWorkspaceNotificationCenter" ? RS_(L"QuickJumpAlertsDescription") : hstring{};
                    if (!description.empty())
                    {
                        const auto item = winrt::make<ActionPaletteItem>(command, action.Item().KeyChordText(), title, description);
                        const auto localized = winrt::make<FilteredCommand>(item);
                        _jumpLabels.emplace(id, localized);
                        append(localized, action.Item().Subtitle());
                        continue;
                    }
                }
                append(action);
            }
        }
        if (!text.empty())
        {
            std::stable_sort(results.begin(), results.end(), [](const auto& a, const auto& b) { return a.Weight() > b.Weight(); });
        }
        if (!nested && listDirsOnly)
        {
            if (text.empty())
            {
                std::vector<winrt::TerminalApp::FilteredCommand> prevRows;
                std::vector<winrt::TerminalApp::FilteredCommand> favRows;
                std::vector<winrt::TerminalApp::FilteredCommand> recentRows;
                std::vector<winrt::TerminalApp::FilteredCommand> otherRows;
                for (auto& row : results)
                {
                    const auto e = jumpEntry(row);
                    if (e && e->PreviousDirectory)
                    {
                        prevRows.push_back(std::move(row));
                    }
                    else if (e && e->Directory && e->Favorite)
                    {
                        favRows.push_back(std::move(row));
                    }
                    else if (e && e->Directory)
                    {
                        recentRows.push_back(std::move(row));
                    }
                    else
                    {
                        otherRows.push_back(std::move(row));
                    }
                }
                results.clear();
                const auto pushGroup = [&](std::vector<winrt::TerminalApp::FilteredCommand>& group, const hstring& heading, const hstring& glyph) {
                    if (!group.empty())
                    {
                        const auto first = winrt::get_self<FilteredCommand>(group.front());
                        first->JumpGroup(heading);
                        first->JumpGroupGlyph(glyph);
                        for (auto& item : group)
                        {
                            results.push_back(std::move(item));
                        }
                    }
                };
                if (showChainDirs)
                {
                    for (auto& item : prevRows)
                    {
                        results.push_back(std::move(item));
                    }
                    for (auto& item : favRows)
                    {
                        results.push_back(std::move(item));
                    }
                    for (auto& item : recentRows)
                    {
                        results.push_back(std::move(item));
                    }
                    if (!results.empty())
                    {
                        const auto first = winrt::get_self<FilteredCommand>(results.front());
                        first->JumpGroup(hstring{ RS_fmt(L"QuickJumpChainAgentToDirGroup", _jumpLockedPresetName) });
                        first->JumpGroupGlyph(L"\xE8B7");
                    }
                }
                else
                {
                    pushGroup(prevRows, RS_(L"QuickJumpDirGroupBack"), L"\xE72B");
                    pushGroup(favRows, RS_(L"QuickJumpDirGroupFav"), L"\xE735");
                    pushGroup(recentRows, RS_(L"QuickJumpDirGroupRecent"), L"\xE8B7");
                    for (auto& item : otherRows)
                    {
                        results.push_back(std::move(item));
                    }
                }
            }
            else if (!results.empty())
            {
                winrt::get_self<FilteredCommand>(results.front())->JumpGroup(RS_(L"QuickJumpResults") + L" · " + to_hstring(results.size()));
            }

            size_t hotkeyNum = 1;
            const bool filtering = !text.empty();
            for (const auto& row : results)
            {
                const auto e = jumpEntry(row);
                auto impl = winrt::get_self<FilteredCommand>(row);
                if (e && e->PreviousDirectory)
                {
                    impl->SetJumpQuickKey(L"-");
                }
                else if (e && e->Directory && hotkeyNum <= 9)
                {
                    impl->SetJumpQuickKey(hstring{ FormatQuickJumpDirectoryHotkey(hotkeyNum++, filtering) });
                }
            }
        }
        else if (!nested && listAgentsOnly)
        {
            bool promotedRemembered = false;
            if (showChainAgents && text.empty() && !_jumpLockedDirRememberedPresetId.empty() && !results.empty())
            {
                for (size_t i = 0; i < results.size(); ++i)
                {
                    if (const auto e = jumpEntry(results[i]); e && e->AgentPreset && e->Identity == _jumpLockedDirRememberedPresetId)
                    {
                        if (i > 0)
                        {
                            std::rotate(results.begin(), results.begin() + i, results.begin() + i + 1);
                        }
                        promotedRemembered = true;
                        break;
                    }
                }
            }
            if (!results.empty())
            {
                const auto first = winrt::get_self<FilteredCommand>(results.front());
                if (text.empty())
                {
                    if (showChainAgents)
                    {
                        first->JumpGroup(hstring{ promotedRemembered ?
                                                      RS_fmt(L"QuickJumpChainDirToAgentRememberedGroup", _jumpLockedDirName) :
                                                      RS_fmt(L"QuickJumpChainDirToAgentGroup", _jumpLockedDirName) });
                    }
                    else
                    {
                        first->JumpGroup(RS_(L"QuickJumpAgentGroup"));
                    }
                    first->JumpGroupGlyph(L"\xE945");
                }
                else
                {
                    first->JumpGroup(RS_(L"QuickJumpResults") + L" · " + to_hstring(results.size()));
                }
            }
            size_t hotkeyNum = 1;
            const bool filtering = !text.empty();
            for (const auto& row : results)
            {
                if (const auto e = jumpEntry(row); e && e->AgentPreset && hotkeyNum <= 9)
                {
                    winrt::get_self<FilteredCommand>(row)->SetJumpQuickKey(hstring{ FormatQuickJumpDirectoryHotkey(hotkeyNum++, filtering) });
                }
            }
        }
        else if (!nested && scope == JumpScope::All && text.empty())
        {
            _orderJumpHome(results);
        }
        else if (!results.empty() && !nested)
        {
            winrt::get_self<FilteredCommand>(results.front())->JumpGroup(RS_(L"QuickJumpResults") + L" · " + to_hstring(results.size()));
        }
    }

    void CommandPalette::_rememberJump(const winrt::TerminalApp::FilteredCommand& row)
    {
        const auto key = jumpKey(row);
        if (!key.empty())
        {
            std::erase(_recentJumps, key);
            _recentJumps.insert(_recentJumps.begin(), key);
            if (_recentJumps.size() > 3)
            {
                _recentJumps.pop_back();
            }
        }
    }

    void CommandPalette::_orderJumpHome(std::vector<winrt::TerminalApp::FilteredCommand>& rows)
    {
        size_t next = 0;
        const auto promote = [&](const auto& matches) {
            auto start = rows.begin() + next;
            const auto found = std::find_if(start, rows.end(), matches);
            if (found != rows.end())
            {
                std::rotate(start, found, found + 1);
                ++next;
            }
        };
        for (const auto& key : _recentJumps)
        {
            promote([&](const auto& row) { return jumpKey(row) == key; });
        }
        const auto recent = next != 0;
        if (!recent)
        {
            promote([](const auto& row) { const auto e = jumpEntry(row); return e && e->Provider == L"all"; });
            const auto before = next;
            promote([](const auto& row) { const auto e = jumpEntry(row); return e && e->Scope == JumpScope::Terminals && e->Icon == L"\xE968"; });
            if (before == next)
            {
                promote([](const auto& row) { const auto e = jumpEntry(row); return e && e->Scope == JumpScope::Terminals; });
            }
            promote([](const auto& row) { const auto e = jumpEntry(row); return e && e->Directory; });
        }
        const auto commonStart = next;
        for (const auto id : { L"Terminal.SplitPaneRight", L"Terminal.OpenWorkspaceNotificationCenter", L"Terminal.OpenSettingsUI",
                               L"Terminal.OpenNewTab", L"Terminal.OpenNewWorkspace", L"Terminal.ToggleWorkspaceSidebar" })
        {
            promote([&](const auto& row) { return row.Item().Type() == PaletteItemType::Action && jumpKey(row) == id; });
        }
        const auto heading = [&](size_t i, const hstring& text, const hstring& glyph) {
            if (i < rows.size())
            {
                const auto item = winrt::get_self<FilteredCommand>(rows[i]);
                item->JumpGroupGlyph(glyph);
                item->JumpGroup(text);
            }
        };
        if (commonStart)
        {
            heading(0, recent ? RS_(L"QuickJumpRecent") : RS_(L"QuickJumpAccess"), recent ? L"\xE81C" : L"\xE734");
        }
        if (next > commonStart)
        {
            heading(commonStart, RS_(L"QuickJumpCommon"), L"\xE945");
        }
        heading(next, RS_(L"QuickJumpMore"), L"\xE8FD");
    }

    void CommandPalette::_renderJumpMetrics(const JumpPreview& preview)
    {
        const auto chart = _jumpChart();
        const auto ticks = _jumpTicks();
        const auto metrics = _jumpMetrics();
        chart.Children().Clear();
        chart.ColumnDefinitions().Clear();
        ticks.Children().Clear();
        ticks.ColumnDefinitions().Clear();
        metrics.Children().Clear();
        _jumpTrend().Visibility(preview.Trend.empty() ? Visibility::Collapsed : Visibility::Visible);
        metrics.Visibility(preview.Metrics.empty() ? Visibility::Collapsed : Visibility::Visible);
        if (preview.Trend.empty())
        {
            return;
        }

        const auto peak = *std::max_element(preview.Trend.begin(), preview.Trend.end());
        const auto normalBrush = Resources().Lookup(box_value(L"JumpBar")).as<Media::Brush>();
        const auto peakBrush = Resources().Lookup(box_value(L"JumpPeak")).as<Media::Brush>();
        int index = 0;
        for (const auto value : preview.Trend)
        {
            column(chart);
            Border bar;
            bar.Background(value == peak ? peakBrush : normalBrush);
            bar.CornerRadius({ 3, 3, 0, 0 });
            bar.VerticalAlignment(VerticalAlignment::Bottom);
            bar.Height(peak ? (chart.Height() - 2) * static_cast<double>(value) / static_cast<double>(peak) : 0);
            ToolTipService::SetToolTip(bar, box_value(to_hstring(value) + L" tokens"));
            Grid::SetColumn(bar, index++);
            chart.Children().Append(bar);
        }
        const auto hourly = _jumpRange == L"24h";
        const int intervals = hourly ? 4 : 3;
        for (int i = 0; i <= intervals; ++i)
        {
            column(ticks);
            const auto offset = static_cast<int>(preview.Trend.size()) * (intervals - i) / intervals;
            const auto text = label(i == intervals ? RS_(L"QuickJumpNow") : L"−" + to_hstring(offset) + (hourly ? L"h" : L"d"), 11);
            text.HorizontalAlignment(i == 0 ? HorizontalAlignment::Left : i == intervals ? HorizontalAlignment::Right : HorizontalAlignment::Center);
            Grid::SetColumn(text, i);
            ticks.Children().Append(text);
        }

        const auto metricHeight = _jumpRowHeight < 50 ? 25.0 : 31.0;
        const auto addRow = [&](const JumpMetric& metric, bool header) {
            Grid line;
            line.ColumnSpacing(8);
            line.Height(header ? 21 : metricHeight);
            column(line, metric.Provider.empty() && !header ? 118 : 76, GridUnitType::Pixel);
            column(line);
            column(line, metric.Value.empty() ? 0 : 55, GridUnitType::Pixel);
            column(line, 46, GridUnitType::Pixel);
            const auto color = metric.Provider.empty() ? mint : providerColor(metric.Provider);
            const auto name = label(metric.Label, header ? 11.5 : 12.5, header ? muted : Color{ 255, 218, 227, 245 });
            if (!header)
            {
                if (!metric.Provider.empty())
                {
                    name.Margin({ 14, 0, 0, 0 });
                    Border dot;
                    dot.Width(8);
                    dot.Height(8);
                    dot.CornerRadius({ 3, 3, 3, 3 });
                    dot.HorizontalAlignment(HorizontalAlignment::Left);
                    dot.Background(Brush{ color });
                    line.Children().Append(dot);
                }
                Grid track;
                track.Height(5);
                track.Background(Brush{ Color{ 255, 34, 41, 56 } });
                track.CornerRadius({ 3, 3, 3, 3 });
                const auto percent = std::clamp(metric.Percent, 0.0, 100.0);
                column(track, percent);
                column(track, 100.0 - percent);
                Border fill;
                fill.CornerRadius({ 3, 3, 3, 3 });
                fill.Background(Brush{ color });
                track.Children().Append(fill);
                Grid::SetColumn(track, 1);
                line.Children().Append(track);
            }
            line.Children().Append(name);
            const auto tokens = label(metric.Value, 12, header ? muted : Color{ 255, 218, 227, 245 });
            const auto share = label(header ? RS_(L"QuickJumpShare") : hstring{ fmt::format(L"{:.1f}%", metric.Percent) }, 12);
            tokens.HorizontalAlignment(HorizontalAlignment::Right);
            share.HorizontalAlignment(HorizontalAlignment::Right);
            Grid::SetColumn(tokens, 2);
            Grid::SetColumn(share, 3);
            line.Children().Append(tokens);
            line.Children().Append(share);
            if (!metric.Provider.empty())
            {
                Button button;
                button.Style(Resources().Lookup(box_value(L"JumpButton")).as<Windows::UI::Xaml::Style>());
                button.Height(metricHeight);
                button.Padding({ 0, 0, 0, 0 });
                button.BorderThickness({ 0, 0, 0, 0 });
                button.Background(Brush{ Color{} });
                button.HorizontalAlignment(HorizontalAlignment::Stretch);
                button.HorizontalContentAlignment(HorizontalAlignment::Stretch);
                button.Content(line);
                button.Tag(box_value(metric.Provider));
                button.Click({ get_weak(), &CommandPalette::_quickJumpClick });
                Automation::AutomationProperties::SetName(button, metric.Label + L" " + metric.Value + L" tokens");
                metrics.Children().Append(button);
            }
            else
            {
                metrics.Children().Append(line);
            }
        };

        if (!preview.Metrics.empty() && !preview.Metrics.front().Provider.empty())
        {
            addRow({ RS_(L"QuickJumpTools"), L"Tokens", 0, {} }, true);
        }
        for (const auto& metric : preview.Metrics)
        {
            addRow(metric, false);
        }
    }

    void CommandPalette::RefreshQuickJumpPreview()
    {
        if (_currentMode != CommandPaletteMode::QuickJumpMode)
        {
            return;
        }
        const auto list = _filteredActionsView();
        const auto row = list.SelectedItem().try_as<winrt::TerminalApp::FilteredCommand>();
        const auto entry = jumpEntry(row);
        const auto directory = entry && entry->Directory;
        const auto agentPreset = entry && entry->AgentPreset;
        const bool chained = _jumpChainMode != JumpChainMode::None;
        const auto multiAction = directory || agentPreset || chained;
        const auto usage = entry && entry->Scope == JumpScope::Usage;
        const auto showDetail = row && (!_jumpNarrow || _jumpShowPreview);
        list.Visibility(showDetail && _jumpNarrow ? Visibility::Collapsed : Visibility::Visible);
        _jumpPreview().Visibility(showDetail ? Visibility::Visible : Visibility::Collapsed);
        _jumpPeek().Visibility(row && _jumpNarrow ? Visibility::Visible : Visibility::Collapsed);
        _jumpPeek().Content(box_value(_jumpShowPreview ? RS_(L"QuickJumpBack") : RS_(L"QuickJumpPreview")));
        _jumpEdit().Visibility(!chained && (directory || agentPreset) ? Visibility::Visible : Visibility::Collapsed);
        _jumpRemove().Visibility(!chained && ((directory && entry->Favorite) || agentPreset) ? Visibility::Visible : Visibility::Collapsed);
        _jumpEdit().Content(box_value((agentPreset || (entry && entry->Favorite)) ? RS_(L"QuickJumpEdit") : RS_(L"QuickJumpBookmark")));
        _jumpRemove().Content(box_value(RS_(L"QuickJumpRemove")));
        if (_jumpChainActionBtn)
        {
            if (!chained && !_jumpNarrow && _jumpDirectoriesOnly && directory && !entry->DirectoryPath.empty())
            {
                const bool hasRemembered = !entry->RememberedPresetName.empty();
                _jumpChainActionBtn.Visibility(Visibility::Visible);
                _jumpChainActionBtn.Content(box_value(
                    hasRemembered ?
                        (L"\u26A1 " + RS_(L"QuickJumpDirResumeLastBtn") + L"  Ctrl+R") :
                        (L"\u26A1 " + RS_(L"QuickJumpDirStartAgentBtn") + L"  Tab")));
                ToolTipService::SetToolTip(
                    _jumpChainActionBtn,
                    box_value(hasRemembered ?
                                  hstring{ RS_fmt(L"QuickJumpDirResumeLastTooltip", entry->RememberedPresetName) } :
                                  RS_(L"QuickJumpDirTabAgentTip")));
            }
            else if (!chained && !_jumpNarrow && _jumpAgentsOnly && agentPreset)
            {
                _jumpChainActionBtn.Visibility(Visibility::Visible);
                _jumpChainActionBtn.Content(box_value(RS_(L"QuickJumpAgentPickDirBtn") + L"  Tab"));
                ToolTipService::SetToolTip(_jumpChainActionBtn, box_value(RS_(L"QuickJumpAgentTabDirTip")));
            }
            else
            {
                _jumpChainActionBtn.Visibility(Visibility::Collapsed);
            }
        }
        _jumpCount().Visibility(_jumpNarrow && multiAction ? Visibility::Collapsed : Visibility::Visible);
        _jumpCount().Text(hstring{ fmt::format(L"{} / {}", list.SelectedIndex() + 1, _filteredActions.Size()) });
        _jumpKeys().Visibility(_jumpNarrow || multiAction ? Visibility::Collapsed : Visibility::Visible);
        _jumpDirectoryKeys().Visibility(multiAction && !_jumpNarrow ? Visibility::Visible : Visibility::Collapsed);
        _jumpNewWorkspace().Visibility(_jumpWidth > 0 && _jumpWidth < 835 ? Visibility::Collapsed : Visibility::Visible);
        _jumpPeriodBar().Visibility(usage ? Visibility::Visible : Visibility::Collapsed);
        _jumpTitle().Text(entry && entry->Provider == L"all" ? RS_(L"QuickJumpTrend") : row ? row.Item().Name() : hstring{});
        _jumpPreviewIcon().Glyph(usage ? L"\xE9D9" : row ? row.JumpGlyph() : hstring{});
        JumpPreview preview;
        if (_jumpChainMode == JumpChainMode::DirToAgent && agentPreset && entry->PreviewInDirectory)
        {
            preview = entry->PreviewInDirectory(_jumpLockedDirPath);
            _jumpTitle().Text(_jumpLockedDirName + L"  \u00D7  " + row.Item().Name());
            _jumpPreviewIcon().Glyph(L"\xE945");
            if (!_jumpLockedDirRememberedPresetId.empty() && entry->Identity == _jumpLockedDirRememberedPresetId && !preview.StatusBadge.empty())
            {
                preview.StatusBadge = L"\u2605 " + RS_(L"QuickJumpChainRememberedBadge") + L" \u00B7 " + preview.StatusBadge;
            }
        }
        else if (_jumpChainMode == JumpChainMode::AgentToDir && directory && !entry->DirectoryPath.empty())
        {
            for (const auto& candidate : _jumpItems)
            {
                if (const auto presetEntry = jumpEntry(candidate);
                    presetEntry && presetEntry->AgentPreset && presetEntry->Identity == _jumpLockedPresetId && presetEntry->PreviewInDirectory)
                {
                    preview = presetEntry->PreviewInDirectory(entry->DirectoryPath);
                    break;
                }
            }
            _jumpTitle().Text(row.Item().Name() + L"  \u00D7  " + _jumpLockedPresetName);
            _jumpPreviewIcon().Glyph(L"\xE945");
        }
        else if (entry && entry->Preview)
        {
            preview = entry->Preview(_jumpRange);
        }
        else if (row)
        {
            preview.Details = row.Item().Subtitle();
            preview.Summary = row.JumpBadge();
        }
        _jumpCanClearAndCd = !chained && directory && preview.CanClearAndCd;
        if (multiAction)
        {
            _jumpSplitPane().Content(box_value(L"Alt ↵  " + (_jumpCanClearAndCd ? RS_(L"QuickJumpClearAndCdShort") : RS_(L"QuickJumpSplitShort"))));
            if (_jumpCanClearAndCd)
            {
                _jumpSplitPane().Foreground(Brush{ mint });
                _jumpSplitPane().BorderBrush(Brush{ Color{ 108, 105, 220, 182 } });
                _jumpSplitPane().Background(Brush{ Color{ 36, 105, 220, 182 } });
            }
            else
            {
                _jumpSplitPane().ClearValue(Control::ForegroundProperty());
                _jumpSplitPane().ClearValue(Control::BorderBrushProperty());
                _jumpSplitPane().ClearValue(Control::BackgroundProperty());
            }
            _jumpCopyCd().Content(box_value(L"Ctrl+C  " + ((agentPreset || chained) ? RS_(L"QuickJumpCopyCmdShort") : RS_(L"QuickJumpCopyCdShort"))));
            _jumpCopyCd().Visibility(preview.CommandPreview.empty() ? Visibility::Collapsed : Visibility::Visible);
        }

        const auto action = !preview.PrimaryActionLabel.empty() ? preview.PrimaryActionLabel :
                            usage ? RS_(L"QuickJumpSee") :
                            directory ? RS_(L"QuickJumpJump") :
                            entry && (entry->Scope == JumpScope::Workspaces || entry->Scope == JumpScope::Terminals) ? RS_(L"QuickJumpFocus") :
                            !entry ? RS_(L"QuickJumpExecute") : RS_(L"QuickJumpOpen");
        _jumpOpen().Content(box_value(action));
        _jumpOpen().IsEnabled(row != nullptr);
        if (_jumpOpenAccent != preview.PrimaryActionAccent)
        {
            _jumpOpenAccent = preview.PrimaryActionAccent;
            const auto open = _jumpOpen();
            if (_jumpOpenAccent)
            {
                open.Background(Brush{ Color{ 255, 105, 220, 182 } });
                open.Foreground(Brush{ Color{ 255, 6, 33, 25 } });
                open.BorderBrush(Brush{ Color{ 255, 140, 232, 201 } });
                open.Resources().Insert(box_value(L"ButtonBackgroundPointerOver"), Brush{ Color{ 255, 130, 231, 198 } });
                open.Resources().Insert(box_value(L"ButtonForegroundPointerOver"), Brush{ Color{ 255, 6, 33, 25 } });
                open.Resources().Insert(box_value(L"ButtonBackgroundPressed"), Brush{ Color{ 255, 86, 199, 162 } });
                open.Resources().Insert(box_value(L"ButtonForegroundPressed"), Brush{ Color{ 255, 6, 33, 25 } });
            }
            else
            {
                open.Background(Brush{ Color{ 255, 133, 174, 255 } });
                open.Foreground(Brush{ Color{ 255, 8, 25, 52 } });
                open.BorderBrush(Brush{ Color{ 255, 155, 191, 255 } });
                open.Resources().Insert(box_value(L"ButtonBackgroundPointerOver"), Brush{ Color{ 255, 163, 198, 255 } });
                open.Resources().Insert(box_value(L"ButtonForegroundPointerOver"), Brush{ Color{ 255, 8, 25, 52 } });
                open.Resources().Insert(box_value(L"ButtonBackgroundPressed"), Brush{ Color{ 255, 114, 157, 229 } });
                open.Resources().Insert(box_value(L"ButtonForegroundPressed"), Brush{ Color{ 255, 8, 25, 52 } });
            }
        }

        const auto statusColor = [](const JumpStatusTone tone) noexcept {
            if (tone == JumpStatusTone::Ready)
            {
                return mint;
            }
            if (tone == JumpStatusTone::Danger)
            {
                return red;
            }
            return amber;
        };

        const bool hasStatus = !preview.StatusBadge.empty();
        _jumpStatusPill().Visibility(hasStatus ? Visibility::Visible : Visibility::Collapsed);
        if (hasStatus)
        {
            const auto tone = statusColor(preview.StatusTone);
            _jumpStatusText().Text(preview.StatusBadge);
            _jumpStatusText().Foreground(Brush{ tone });
            _jumpStatusDot().Background(Brush{ tone });
            _jumpStatusPill().Background(Brush{ Color{ 36, tone.R, tone.G, tone.B } });
            _jumpStatusPill().BorderBrush(Brush{ Color{ 108, tone.R, tone.G, tone.B } });
        }

        if (chained)
        {
            _jumpDirModeChipText().Foreground(Brush{ purple });
            _jumpDirModeChip().Background(Brush{ Color{ 44, purple.R, purple.G, purple.B } });
            _jumpDirModeChip().BorderBrush(Brush{ Color{ 126, purple.R, purple.G, purple.B } });
            _jumpDirHeaderStatusPill().Visibility(hasStatus ? Visibility::Visible : Visibility::Collapsed);
            if (hasStatus)
            {
                const auto tone = statusColor(preview.StatusTone);
                _jumpDirHeaderStatusText().Text(preview.StatusBadge);
                _jumpDirHeaderStatusText().Foreground(Brush{ tone });
                _jumpDirHeaderStatusDot().Background(Brush{ tone });
                _jumpDirHeaderStatusPill().Background(Brush{ Color{ 36, tone.R, tone.G, tone.B } });
                _jumpDirHeaderStatusPill().BorderBrush(Brush{ Color{ 108, tone.R, tone.G, tone.B } });
            }
            _jumpDirHeaderHint().Text(_getTrimmedInput().empty() ? RS_(L"QuickJumpChainHintEmpty") : RS_(L"QuickJumpChainHintFilter"));
        }
        else if (_jumpDirectoriesOnly)
        {
            auto headerBadge = preview.StatusBadge;
            auto headerTone = preview.StatusTone;
            if (headerBadge.empty())
            {
                for (const auto& candidate : _jumpItems)
                {
                    if (const auto e = jumpEntry(candidate); e && e->Directory && e->Preview)
                    {
                        const auto sample = e->Preview(_jumpRange);
                        headerBadge = sample.StatusBadge;
                        headerTone = sample.StatusTone;
                        break;
                    }
                }
            }
            const bool hasHeaderStatus = !headerBadge.empty();
            _jumpDirHeaderStatusPill().Visibility(hasHeaderStatus ? Visibility::Visible : Visibility::Collapsed);
            const auto chipTone = statusColor(headerTone);
            _jumpDirModeChipText().Foreground(Brush{ chipTone });
            _jumpDirModeChip().Background(Brush{ Color{ 36, chipTone.R, chipTone.G, chipTone.B } });
            _jumpDirModeChip().BorderBrush(Brush{ Color{ 108, chipTone.R, chipTone.G, chipTone.B } });
            if (hasHeaderStatus)
            {
                _jumpDirHeaderStatusText().Text(headerBadge);
                _jumpDirHeaderStatusText().Foreground(Brush{ chipTone });
                _jumpDirHeaderStatusDot().Background(Brush{ chipTone });
                _jumpDirHeaderStatusPill().Background(Brush{ Color{ 36, chipTone.R, chipTone.G, chipTone.B } });
                _jumpDirHeaderStatusPill().BorderBrush(Brush{ Color{ 108, chipTone.R, chipTone.G, chipTone.B } });
            }
            _jumpDirHeaderHint().Text(_getTrimmedInput().empty() ? RS_(L"QuickJumpDirHintEmpty") : RS_(L"QuickJumpDirHintFilter"));
        }
        else if (_jumpAgentsOnly)
        {
            _jumpDirModeChipText().Foreground(Brush{ purple });
            _jumpDirModeChip().Background(Brush{ Color{ 36, purple.R, purple.G, purple.B } });
            _jumpDirModeChip().BorderBrush(Brush{ Color{ 108, purple.R, purple.G, purple.B } });
            _jumpDirHeaderStatusPill().Visibility(hasStatus ? Visibility::Visible : Visibility::Collapsed);
            if (hasStatus)
            {
                const auto tone = statusColor(preview.StatusTone);
                _jumpDirHeaderStatusText().Text(preview.StatusBadge);
                _jumpDirHeaderStatusText().Foreground(Brush{ tone });
                _jumpDirHeaderStatusDot().Background(Brush{ tone });
                _jumpDirHeaderStatusPill().Background(Brush{ Color{ 36, tone.R, tone.G, tone.B } });
                _jumpDirHeaderStatusPill().BorderBrush(Brush{ Color{ 108, tone.R, tone.G, tone.B } });
            }
            _jumpDirHeaderHint().Text(_getTrimmedInput().empty() ? RS_(L"QuickJumpAgentHintEmpty") : RS_(L"QuickJumpAgentHintFilter"));
        }

        const bool hasCommand = !preview.CommandPreview.empty();
        _jumpCommandCard().Visibility(hasCommand ? Visibility::Visible : Visibility::Collapsed);
        _jumpCommandText().Text(preview.CommandPreview);

        _jumpSummary().Text(preview.Summary);
        _jumpSummary().FontSize(usage ? 31 : 18);
        _jumpSummary().Visibility(preview.Summary.empty() ? Visibility::Collapsed : Visibility::Visible);
        _jumpSummaryRow().Visibility(preview.Summary.empty() && preview.Estimate.empty() ? Visibility::Collapsed : Visibility::Visible);
        _jumpDetails().Text(preview.Details);
        _jumpDetails().Visibility(preview.Details.empty() ? Visibility::Collapsed : Visibility::Visible);
        _jumpUnit().Text(usage && !preview.Summary.empty() ? L"tokens" : L"");
        _jumpEstimate().Text(preview.Estimate.empty() ? hstring{} : RS_(L"QuickJumpEstimate") + L" " + preview.Estimate);
        if (usage)
        {
            selectButton(_jumpPeriods(), _jumpRange == L"30d" ? 2u : _jumpRange == L"7d" ? 1u : 0u, true);
        }
        _renderJumpMetrics(preview);
    }

    bool CommandPalette::_tryInvokeQuickJumpHotkey(const wchar_t key)
    {
        const bool activeAgentList = (_jumpAgentsOnly && _jumpChainMode == JumpChainMode::None) ||
                                     _jumpChainMode == JumpChainMode::DirToAgent;
        const bool activeDirList = (_jumpDirectoriesOnly && _jumpChainMode == JumpChainMode::None) ||
                                   _jumpChainMode == JumpChainMode::AgentToDir;
        if (key == L'-' && activeDirList)
        {
            for (const auto& row : _filteredActions)
            {
                if (const auto e = jumpEntry(row); e && e->PreviousDirectory)
                {
                    _invokeQuickJump(row, JumpIntent::Open);
                    return true;
                }
            }
            return false;
        }
        if (key < L'1' || key > L'9')
        {
            return false;
        }
        const size_t targetIndex = static_cast<size_t>(key - L'0');
        size_t seen = 0;
        for (const auto& row : _filteredActions)
        {
            const auto e = jumpEntry(row);
            const bool matches = activeAgentList ?
                                     (e && e->AgentPreset) :
                                     (e && e->Directory && !e->PreviousDirectory);
            if (matches)
            {
                if (++seen == targetIndex)
                {
                    _invokeQuickJump(row, JumpIntent::Open);
                    return true;
                }
            }
        }
        return false;
    }

    void CommandPalette::_clearQuickJumpChain()
    {
        _jumpChainMode = JumpChainMode::None;
        _jumpLockedDirPath = {};
        _jumpLockedDirName = {};
        _jumpLockedDirRememberedPresetId = {};
        _jumpLockedPresetId = {};
        _jumpLockedPresetName = {};
    }

    bool CommandPalette::_enterQuickJumpChain(const winrt::TerminalApp::FilteredCommand& row)
    {
        const auto entry = jumpEntry(row);
        if (!entry)
        {
            return false;
        }
        if (_jumpDirectoriesOnly && entry->Directory && !entry->DirectoryPath.empty())
        {
            _jumpLockedDirPath = entry->DirectoryPath;
            _jumpLockedDirName = entry->Name;
            _jumpLockedDirRememberedPresetId = entry->RememberedPresetId;
            _jumpLockedPresetId = {};
            _jumpLockedPresetName = {};
            _jumpChainMode = JumpChainMode::DirToAgent;
            SearchBoxPlaceholderText(hstring{ RS_fmt(L"QuickJumpChainDirToAgentSearch", _jumpLockedDirName) });
            _jumpDirModeChipText().Text(_jumpLockedDirName + L"  \u2192  Agent");
            _jumpQuickBookmarkBtn().Content(box_value(L"\u2190 " + RS_(L"QuickJumpChainBackDirs") + L"  Backspace"));
        }
        else if (_jumpAgentsOnly && entry->AgentPreset && !entry->Identity.empty())
        {
            _jumpLockedPresetId = entry->Identity;
            _jumpLockedPresetName = entry->Name;
            _jumpLockedDirPath = {};
            _jumpLockedDirName = {};
            _jumpLockedDirRememberedPresetId = {};
            _jumpChainMode = JumpChainMode::AgentToDir;
            SearchBoxPlaceholderText(hstring{ RS_fmt(L"QuickJumpChainAgentToDirSearch", _jumpLockedPresetName) });
            _jumpDirModeChipText().Text(_jumpLockedPresetName + L"  \u2192  " + RS_(L"QuickJumpDirectories"));
            _jumpQuickBookmarkBtn().Content(box_value(L"\u2190 " + RS_(L"QuickJumpChainBackAgents") + L"  Backspace"));
        }
        else
        {
            return false;
        }

        _jumpShowPreview = false;
        _searchBox().Text(L"");
        _lastFilterTextWasEmpty = true;
        _filterTextChanged(nullptr, nullptr);
        _searchBox().Focus(FocusState::Programmatic);
        return true;
    }

    void CommandPalette::_exitQuickJumpChain()
    {
        if (_jumpChainMode == JumpChainMode::None)
        {
            return;
        }
        const auto restoreDirPath = _jumpLockedDirPath;
        const auto restorePresetId = _jumpLockedPresetId;
        const bool wasDirToAgent = _jumpChainMode == JumpChainMode::DirToAgent;
        _clearQuickJumpChain();

        if (_jumpDirectoriesOnly)
        {
            SearchBoxPlaceholderText(RS_(L"QuickJumpDirSearch"));
            _jumpDirModeChipText().Text(RS_(L"QuickJumpDirChip"));
            _jumpQuickBookmarkBtn().Content(box_value(L"\u2605 " + RS_(L"QuickJumpBookmarkCurrent") + L"  Ctrl+D"));
        }
        else if (_jumpAgentsOnly)
        {
            SearchBoxPlaceholderText(RS_(L"QuickJumpAgentSearch"));
            _jumpDirModeChipText().Text(RS_(L"QuickJumpAgentChip"));
            _jumpQuickBookmarkBtn().Content(box_value(L"\uFF0B " + RS_(L"QuickJumpAgentNewBtn") + L"  Ctrl+N"));
        }

        _jumpShowPreview = false;
        _searchBox().Text(L"");
        _lastFilterTextWasEmpty = true;
        _filterTextChanged(nullptr, nullptr);

        for (uint32_t i = 0; i < _filteredActions.Size(); ++i)
        {
            const auto candidate = _filteredActions.GetAt(i);
            const auto candidateEntry = jumpEntry(candidate);
            const bool matched = wasDirToAgent ?
                                     (candidateEntry && candidateEntry->Directory && candidateEntry->DirectoryPath == restoreDirPath) :
                                     (candidateEntry && candidateEntry->AgentPreset && candidateEntry->Identity == restorePresetId);
            if (matched)
            {
                _filteredActionsView().SelectedIndex(static_cast<int32_t>(i));
                _filteredActionsView().ScrollIntoView(candidate);
                break;
            }
        }
        RefreshQuickJumpPreview();
        _searchBox().Focus(FocusState::Programmatic);
    }

    bool CommandPalette::_launchRememberedAgentForDirectory(const winrt::TerminalApp::FilteredCommand& row)
    {
        const auto entry = jumpEntry(row);
        if (!entry || !entry->Directory || entry->DirectoryPath.empty())
        {
            return false;
        }
        if (!entry->RememberedPresetId.empty() && QuickJumpLaunchAgentInDirectory)
        {
            const auto launch = QuickJumpLaunchAgentInDirectory;
            const auto presetId = entry->RememberedPresetId;
            const auto dirPath = entry->DirectoryPath;
            _close();
            launch(presetId, dirPath, JumpIntent::Open);
            return true;
        }
        return _enterQuickJumpChain(row);
    }

    void CommandPalette::_quickJumpBookmarkCurrent()
    {
        if (QuickJumpBookmarkCurrent && QuickJumpBookmarkCurrent())
        {
            _jumpItems.clear();
            if (QuickJumpSource)
            {
                for (auto& entry : QuickJumpSource())
                {
                    _jumpItems.emplace_back(winrt::make<FilteredCommand>(winrt::make<QuickJumpItem>(std::move(entry))));
                }
            }
            _filterTextChanged(nullptr, nullptr);
            _searchBox().Focus(FocusState::Programmatic);
            return;
        }
        if (QuickJumpEditCurrent)
        {
            const auto edit = QuickJumpEditCurrent;
            _close();
            edit();
        }
    }

    void CommandPalette::_reorderQuickJumpBookmark(const winrt::TerminalApp::FilteredCommand& row, const int delta)
    {
        const auto entry = jumpEntry(row);
        if (!entry)
        {
            return;
        }
        const bool isFavoriteDir = entry->Directory && entry->Favorite && !entry->PreviousDirectory;
        const bool isAgentPreset = entry->AgentPreset;
        if (!isFavoriteDir && !isAgentPreset)
        {
            return;
        }
        const auto targetIdentity = entry->Identity;
        const bool reordered = isAgentPreset ?
                                   (QuickJumpReorderAgentPreset && QuickJumpReorderAgentPreset(targetIdentity, delta)) :
                                   (QuickJumpReorderBookmark && QuickJumpReorderBookmark(targetIdentity, delta));
        if (!reordered)
        {
            return;
        }
        _jumpItems.clear();
        if (QuickJumpSource)
        {
            for (auto& item : QuickJumpSource())
            {
                _jumpItems.emplace_back(winrt::make<FilteredCommand>(winrt::make<QuickJumpItem>(std::move(item))));
            }
        }
        _filterTextChanged(nullptr, nullptr);
        for (uint32_t i = 0; i < _filteredActions.Size(); ++i)
        {
            const auto candidate = _filteredActions.GetAt(i);
            const auto candidateEntry = jumpEntry(candidate);
            const bool sameItem = candidateEntry && candidateEntry->Identity == targetIdentity &&
                                  (isAgentPreset ? candidateEntry->AgentPreset : (candidateEntry->Directory && candidateEntry->Favorite));
            if (sameItem)
            {
                _filteredActionsView().SelectedIndex(static_cast<int32_t>(i));
                _filteredActionsView().ScrollIntoView(candidate);
                break;
            }
        }
        RefreshQuickJumpPreview();
        _searchBox().Focus(FocusState::Programmatic);
    }

    void CommandPalette::_invokeQuickJump(const winrt::TerminalApp::FilteredCommand& row, const JumpIntent intent)
    {
        if (const auto entry = jumpEntry(row))
        {
            if (_jumpChainMode == JumpChainMode::DirToAgent && entry->AgentPreset && QuickJumpLaunchAgentInDirectory)
            {
                const auto launch = QuickJumpLaunchAgentInDirectory;
                const auto presetId = entry->Identity;
                const auto dirPath = _jumpLockedDirPath;
                const auto target = (intent == JumpIntent::SplitPane || intent == JumpIntent::NewTab ||
                                     intent == JumpIntent::NewWorkspace || intent == JumpIntent::CopyCommand) ?
                                        intent :
                                        JumpIntent::Open;
                _close();
                launch(presetId, dirPath, target);
                return;
            }
            if (_jumpChainMode == JumpChainMode::AgentToDir && entry->Directory && !entry->DirectoryPath.empty() && QuickJumpLaunchAgentInDirectory)
            {
                const auto launch = QuickJumpLaunchAgentInDirectory;
                const auto presetId = _jumpLockedPresetId;
                const auto dirPath = entry->DirectoryPath;
                const auto target = (intent == JumpIntent::SplitPane || intent == JumpIntent::NewTab ||
                                     intent == JumpIntent::NewWorkspace || intent == JumpIntent::CopyCommand) ?
                                        intent :
                                        JumpIntent::Open;
                _close();
                launch(presetId, dirPath, target);
                return;
            }

            // Closing clears both vectors, and the callback may open another overlay.
            const auto invoke = entry->Invoke;
            const auto range = _jumpRange;
            const auto target = (entry->Directory || entry->AgentPreset) ? intent : JumpIntent::Open;
            if (intent != JumpIntent::Remove && intent != JumpIntent::Edit &&
                intent != JumpIntent::CopyCommand && intent != JumpIntent::OpenExplorer)
            {
                _rememberJump(row);
            }
            _close();
            invoke(target, range);
        }
    }
}
