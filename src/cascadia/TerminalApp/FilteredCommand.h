// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "HighlightedTextControl.h"
#include "FilteredCommand.g.h"
#include "fzf/fzf.h"

// fwdecl unittest classes
namespace TerminalAppLocalTests
{
    class FilteredCommandTests;
};

namespace winrt::TerminalApp::implementation
{
    struct FilteredCommand : FilteredCommandT<FilteredCommand>
    {
        FilteredCommand() = default;
        FilteredCommand(const winrt::TerminalApp::IPaletteItem& item);

        void UpdateFilter(std::shared_ptr<fzf::matcher::Pattern> pattern);

        static int Compare(const winrt::TerminalApp::FilteredCommand& first, const winrt::TerminalApp::FilteredCommand& second);

        bool HasSubtitle();

        winrt::hstring JumpGlyph() const;
        winrt::hstring JumpBadge() const;
        Windows::UI::Color JumpAccent() const;
        void SetJumpQuickKey(winrt::hstring key);

        til::property_changed_event PropertyChanged;
        WINRT_OBSERVABLE_PROPERTY(winrt::TerminalApp::IPaletteItem, Item, PropertyChanged.raise, nullptr);
        WINRT_OBSERVABLE_PROPERTY(winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::HighlightedRun>, NameHighlights, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::Windows::Foundation::Collections::IVector<winrt::TerminalApp::HighlightedRun>, SubtitleHighlights, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(int, Weight, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, JumpGroup, PropertyChanged.raise);
        WINRT_OBSERVABLE_PROPERTY(winrt::hstring, JumpGroupGlyph, PropertyChanged.raise, L"\xE721");
        WINRT_OBSERVABLE_PROPERTY(double, JumpRowHeight, PropertyChanged.raise, 55.0);
        WINRT_OBSERVABLE_PROPERTY(bool, JumpSelected, PropertyChanged.raise, false);

    private:
        std::shared_ptr<fzf::matcher::Pattern> _pattern;
        winrt::hstring _jumpQuickKey;
        void _update();
        Windows::UI::Xaml::Data::INotifyPropertyChanged::PropertyChanged_revoker _itemChangedRevoker;

        friend class TerminalAppLocalTests::FilteredCommandTests;
    };
}

namespace winrt::TerminalApp::factory_implementation
{
    BASIC_FACTORY(FilteredCommand);
}
