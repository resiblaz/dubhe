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

        void selectButton(const StackPanel& panel, const uint32_t selected)
        {
            const auto children = panel.Children();
            for (uint32_t i = 0; i < children.Size(); ++i)
            {
                children.GetAt(i).as<Primitives::ToggleButton>().IsChecked(i == selected);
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
    }

    void CommandPalette::_setupQuickJump(const bool enabled)
    {
        _jumpItems.clear();
        _jumpScope = JumpScope::All;
        _jumpRange = ranges[0];
        Grid::SetColumn(_backdrop(), enabled ? 0 : 1);
        Grid::SetColumnSpan(_backdrop(), enabled ? 3 : 1);
        _backdrop().MaxWidth(enabled ? 920.0 : std::numeric_limits<double>::infinity());
        _jumpScopeBar().Visibility(enabled ? Visibility::Visible : Visibility::Collapsed);
        _jumpFooter().Visibility(enabled ? Visibility::Visible : Visibility::Collapsed);
        _jumpPreview().Visibility(Visibility::Collapsed);
        _noMatchesText().Visibility(Visibility::Collapsed);
        if (!enabled)
        {
            return;
        }

        if (_jumpScopes().Children().Size() == 0)
        {
            const auto add = [this](const StackPanel& panel, const hstring& name, int tag) {
                Primitives::ToggleButton button;
                button.Content(box_value(name));
                button.Tag(box_value(tag));
                button.MinWidth(0);
                button.Padding({ 10, 4, 10, 4 });
                button.FontSize(12);
                button.Click({ get_weak(), &CommandPalette::_quickJumpClick });
                panel.Children().Append(button);
            };
            const std::array<hstring, static_cast<size_t>(JumpScope::Count)> labels{
                RS_(L"QuickJumpAll"), RS_(L"QuickJumpActions"), RS_(L"QuickJumpWorkspaces"),
                RS_(L"QuickJumpTerminals"), RS_(L"QuickJumpDirectories"), RS_(L"UsageOverlay_Title"), RS_(L"QuickJumpHistory")
            };
            int index = 0;
            for (const auto& label : labels)
            {
                add(_jumpScopes(), label, index++);
            }
            for (const auto range : ranges)
            {
                add(_jumpPeriods(), hstring{ range }, index++);
            }
            _backdrop().SizeChanged([weak = get_weak()](auto&&, const auto& e) {
                if (const auto self = weak.get(); self && self->_currentMode == CommandPaletteMode::QuickJumpMode)
                {
                    self->_jumpPreview().Visibility(e.NewSize().Width >= 670 ? Visibility::Visible : Visibility::Collapsed);
                }
            });
        }
        if (QuickJumpSource)
        {
            for (auto& entry : QuickJumpSource())
            {
                _jumpItems.emplace_back(winrt::make<FilteredCommand>(winrt::make<QuickJumpItem>(std::move(entry))));
            }
        }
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
        if (sender == _jumpOpen())
        {
            _dispatchCommand(row);
        }
        else if (sender == _jumpEdit() || sender == _jumpRemove())
        {
            _invokeQuickJump(row, sender == _jumpEdit() ? JumpIntent::Edit : JumpIntent::Remove);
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
        const auto parsed = JumpQuery::Parse(_getTrimmedInput(), _jumpScope, _jumpRange);
        const auto scope = nested ? JumpScope::Actions : parsed.Scope;
        _jumpRange = parsed.Range;
        _jumpScopeBar().Visibility(nested ? Visibility::Collapsed : Visibility::Visible);
        selectButton(_jumpScopes(), static_cast<uint32_t>(scope));
        NoMatchesText(scope == JumpScope::History && parsed.Text.empty() ? RS_(L"QuickJumpNoHistory") : RS_(L"CommandPalette_NoMatchesText/Text"));
        const hstring text{ (scope == JumpScope::Actions || scope == JumpScope::All) && parsed.Text == L"分屏" ? L"split" : parsed.Text };
        const auto pattern = std::make_shared<fzf::matcher::Pattern>(fzf::matcher::ParsePattern(text));
        const auto append = [&](const winrt::TerminalApp::FilteredCommand& row) {
            auto impl = winrt::get_self<FilteredCommand>(row);
            impl->UpdateFilter(pattern);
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
                const auto itemScope = jumpEntry(row)->Scope;
                // Do not show private session titles or notifications on the default landing screen.
                if (scope == itemScope || (scope == JumpScope::All && (itemScope != JumpScope::History || !text.empty())))
                {
                    append(row);
                }
            }
        }

        if (scope == JumpScope::All || scope == JumpScope::Actions)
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
                append(action);
            }
        }
        if (!text.empty())
        {
            std::stable_sort(results.begin(), results.end(), [](const auto& a, const auto& b) { return a.Weight() > b.Weight(); });
        }
    }

    void CommandPalette::RefreshQuickJumpPreview()
    {
        if (_currentMode != CommandPaletteMode::QuickJumpMode)
        {
            return;
        }
        const auto row = _filteredActionsView().SelectedItem().try_as<winrt::TerminalApp::FilteredCommand>();
        const auto entry = jumpEntry(row);
        const auto directory = entry && entry->Directory;
        const auto usage = entry && entry->Scope == JumpScope::Usage;
        _jumpEdit().Visibility(directory ? Visibility::Visible : Visibility::Collapsed);
        _jumpRemove().Visibility(directory && entry->Favorite ? Visibility::Visible : Visibility::Collapsed);
        _jumpEdit().Content(box_value(entry && entry->Favorite ? RS_(L"QuickJumpEdit") : RS_(L"QuickJumpBookmark")));
        _jumpRemove().Content(box_value(RS_(L"QuickJumpRemove")));
        _jumpOpen().Content(box_value(usage ? RS_(L"QuickJumpDetails") : RS_(L"QuickJumpOpen")));
        _jumpOpen().IsEnabled(row != nullptr);
        _jumpHint().Text(directory ? RS_(L"QuickJumpDirectoryHint") : RS_(L"QuickJumpHint"));
        _jumpPreview().Visibility(_backdrop().ActualWidth() >= 670 ? Visibility::Visible : Visibility::Collapsed);
        _jumpPeriods().Visibility(usage ? Visibility::Visible : Visibility::Collapsed);
        _jumpTitle().Text(row ? row.Item().Name() : hstring{});
        JumpPreview preview;
        if (entry && entry->Preview)
        {
            preview = entry->Preview(_jumpRange);
        }
        else if (row)
        {
            preview.Details = row.Item().Subtitle();
            preview.Summary = row.Item().KeyChordText();
        }
        _jumpSummary().Text(preview.Summary);
        _jumpSummary().Visibility(preview.Summary.empty() ? Visibility::Collapsed : Visibility::Visible);
        _jumpDetails().Text(preview.Details);
        _jumpChart().Visibility(preview.Trend.empty() ? Visibility::Collapsed : Visibility::Visible);
        if (usage)
        {
            selectButton(_jumpPeriods(), _jumpRange == L"30d" ? 2u : _jumpRange == L"7d" ? 1u : 0u);
        }
        if (!preview.Trend.empty())
        {
            const auto chart = _jumpChart();
            chart.Children().Clear();
            chart.ColumnDefinitions().Clear();
            const auto peak = *std::max_element(preview.Trend.begin(), preview.Trend.end());
            const Media::SolidColorBrush brush{ Windows::UI::ColorHelper::FromArgb(255, 92, 178, 219) };
            int index = 0;
            for (const auto value : preview.Trend)
            {
                ColumnDefinition col;
                col.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
                chart.ColumnDefinitions().Append(col);
                Border bar;
                bar.Background(brush);
                bar.CornerRadius({ 2, 2, 0, 0 });
                bar.VerticalAlignment(VerticalAlignment::Bottom);
                bar.Height(peak ? 64.0 * static_cast<double>(value) / static_cast<double>(peak) : 0);
                Grid::SetColumn(bar, index++);
                chart.Children().Append(bar);
            }
        }
    }

    void CommandPalette::_invokeQuickJump(const winrt::TerminalApp::FilteredCommand& row, const JumpIntent intent)
    {
        if (const auto entry = jumpEntry(row))
        {
            // Closing clears both vectors, and the callback may open another overlay.
            const auto invoke = entry->Invoke;
            const auto range = _jumpRange;
            const auto target = entry->Directory ? intent : JumpIntent::Open;
            _close();
            invoke(target, range);
        }
    }
}
