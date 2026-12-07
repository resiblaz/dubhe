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
    bool TerminalPage::_IsDesktopUsageFeatureEnabled() noexcept
    {
        wchar_t envBuf[32]{};
        const auto envLen = GetEnvironmentVariableW(L"DUBHE_ENABLE_USAGE", envBuf, static_cast<DWORD>(std::size(envBuf)));
        if (envLen > 0 && envLen < std::size(envBuf))
        {
            std::wstring_view raw{ envBuf, envLen };
            while (!raw.empty() && (raw.front() == L' ' || raw.front() == L'\t'))
            {
                raw.remove_prefix(1);
            }
            while (!raw.empty() && (raw.back() == L' ' || raw.back() == L'\t'))
            {
                raw.remove_suffix(1);
            }
            if (til::equals_insensitive_ascii(raw, L"1") ||
                til::equals_insensitive_ascii(raw, L"true") ||
                til::equals_insensitive_ascii(raw, L"yes") ||
                til::equals_insensitive_ascii(raw, L"on"))
            {
                return true;
            }
            if (til::equals_insensitive_ascii(raw, L"0") ||
                til::equals_insensitive_ascii(raw, L"false") ||
                til::equals_insensitive_ascii(raw, L"no") ||
                til::equals_insensitive_ascii(raw, L"off"))
            {
                return false;
            }
        }

        try
        {
            const auto settingsDir = CascadiaSettings::SettingsDirectory();
            if (!settingsDir.empty())
            {
                std::error_code ec;
                const auto marker = std::filesystem::path{ std::wstring_view{ settingsDir } } / L".enable-usage";
                if (std::filesystem::exists(marker, ec) && !ec)
                {
                    return true;
                }
            }
        }
        catch (...)
        {
        }

        return false;
    }

    void TerminalPage::_ToggleUsageOverlay()
    {
        if (!_desktopUsageFeatureEnabled)
        {
            return;
        }
        _SetUsageOverlayOpen(!_usageOverlayOpen);
    }

    void TerminalPage::_SetUsageOverlayOpen(const bool open)
    {
        if (open)
        {
            if (!_desktopUsageFeatureEnabled)
            {
                return;
            }
            if (_workspaceSidebar)
            {
                winrt::get_self<implementation::WorkspaceSidebar>(_workspaceSidebar)->CommitInlineRename(false);
            }
            _CommitInlineRenameSurfaceTab(false);
            if (_workspaceInputOverlayOpen)
            {
                _CloseWorkspaceInputModal(false);
            }
            if (!_usageOverlayLoaded)
            {
                // Materialize the lazy x:Load="False" floating overlay on first open.
                FindName(L"UsageOverlayRoot");
                _usageOverlayLoaded = true;
            }
            _usageOverlayOpen = true;
            UsageOverlayRoot().Visibility(Visibility::Visible);
            _RenderUsageOverlay();
            _RefreshUsageOverlayAsync(true);
            UsageCloseButton().Focus(FocusState::Programmatic);
        }
        else
        {
            _usageOverlayOpen = false;
            if (_usageOverlayLoaded)
            {
                UsageOverlayRoot().Visibility(Visibility::Collapsed);
            }
            _FocusCurrentTab(true);
        }
    }

    safe_void_coroutine TerminalPage::_RefreshUsageOverlayAsync(const bool updateOverlayUi)
    {
        if (!_desktopUsageFeatureEnabled)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        const auto generation = ++_usageRefreshGeneration;
        co_await winrt::resume_background();
        auto snapshot = WorkspaceUsageInspector::InspectCurrentUser();
        co_await wil::resume_foreground(dispatcher);

        if (const auto page = weakThis.get())
        {
            if (generation != page->_usageRefreshGeneration)
            {
                co_return;
            }
            page->_usageSnapshot = std::move(snapshot);
            if (page->_workspaceSidebar)
            {
                const auto sidebarImpl = winrt::get_self<implementation::WorkspaceSidebar>(page->_workspaceSidebar);
                if (page->_usageSnapshot.TotalLast24hTokens > 0)
                {
                    sidebarImpl->UpdateUsageFooterSummary(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_UsageFooterWithTokens", WorkspaceUsageInspector::FormatTokens(page->_usageSnapshot.TotalLast24hTokens)) });
                }
                else
                {
                    sidebarImpl->UpdateUsageFooterSummary({});
                }
            }
            if (updateOverlayUi && page->_usageOverlayLoaded && page->_usageOverlayOpen)
            {
                page->_RenderUsageOverlay();
            }
        }
    }

    void TerminalPage::_RenderUsageOverlay()
    {
        if (!_usageOverlayLoaded)
        {
            return;
        }

        const auto& snap = _usageSnapshot;
        const auto activePillBg = SolidColorBrush{ ColorHelper::FromArgb(0x20, 0xFF, 0xFF, 0xFF) };
        const auto transparentBg = SolidColorBrush{ Colors::Transparent() };
        const auto primaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0xEE, 0xF2, 0xF8) };
        const auto mutedFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x66, 0x70, 0x85) };

        const auto styleToggle = [&](const Button& btn, const bool active) {
            btn.Background(active ? activePillBg : transparentBg);
            btn.Foreground(active ? primaryFg : mutedFg);
        };

        UsageTitleText().Text(RS_(L"UsageOverlay_Title"));
        UsageFilterAllButton().Content(box_value(RS_(L"UsageOverlay_FilterAll")));
        styleToggle(UsageRange1dButton(), !_usageRange7d);
        styleToggle(UsageRange7dButton(), _usageRange7d);
        styleToggle(UsageFilterAllButton(), _usageProviderFilter == L"all");
        styleToggle(UsageFilterClaudeButton(), _usageProviderFilter == L"claude");
        styleToggle(UsageFilterCodexButton(), _usageProviderFilter == L"codex");
        styleToggle(UsageFilterAgyButton(), _usageProviderFilter == L"agy");

        UsageTokensKickerText().Text(_usageRange7d ? RS_(L"UsageOverlay_TokensLast7d") : RS_(L"UsageOverlay_TokensLast24h"));
        UsageScopeBadgeText().Text(_usageProviderFilter == L"all"    ? L"3 agents" :
                                   _usageProviderFilter == L"claude" ? L"CLAUDE" :
                                   _usageProviderFilter == L"codex"  ? L"CODEX" :
                                                                       L"AGY");

        // Build bar chart from 24h or 7d buckets
        const auto barChartGrid = UsageBarChartGrid();
        const auto axisGrid = UsageChartAxisGrid();
        barChartGrid.Children().Clear();
        barChartGrid.ColumnDefinitions().Clear();
        axisGrid.Children().Clear();
        axisGrid.ColumnDefinitions().Clear();

        const size_t bucketCount = _usageRange7d ? snap.Buckets7d.size() : snap.Buckets24h.size();
        std::vector<uint64_t> values(bucketCount, 0);
        uint64_t totalWindowTokens = 0;
        uint64_t maxVal = 0;
        size_t peakIdx = 0;
        for (size_t i = 0; i < bucketCount; ++i)
        {
            const auto& bucket = _usageRange7d ? snap.Buckets7d[i] : snap.Buckets24h[i];
            const auto v = bucket.TokensForProvider(_usageProviderFilter);
            values[i] = v;
            totalWindowTokens += v;
            if (v > maxVal)
            {
                maxVal = v;
                peakIdx = i;
            }
        }

        UsageHeroTokensText().Text(WorkspaceUsageInspector::FormatTokens(totalWindowTokens));
        const auto& peakBucket = _usageRange7d ? snap.Buckets7d[peakIdx] : snap.Buckets24h[peakIdx];
        const auto peakLabel = peakBucket.Label.empty() ? std::wstring{ L"--" } : peakBucket.Label;
        UsagePeakSubtitleText().Text(winrt::hstring{ RS_fmt(_usageRange7d ? L"UsageOverlay_PeakDay" : L"UsageOverlay_PeakHour",
                                                            peakLabel,
                                                            WorkspaceUsageInspector::FormatTokens(maxVal)) });

        const auto makeBarBrush = [](const bool isPeak) {
            LinearGradientBrush brush{};
            brush.StartPoint({ 0.0, 0.0 });
            brush.EndPoint({ 0.0, 1.0 });
            GradientStop s0{};
            s0.Offset(0.0);
            s0.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0xC3, 0xD6, 0xFF) : ColorHelper::FromArgb(0xFF, 0x9D, 0xB9, 0xFF));
            GradientStop s1{};
            s1.Offset(0.55);
            s1.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0x7A, 0xA2, 0xF7) : ColorHelper::FromArgb(0xFF, 0x68, 0x8A, 0xE8));
            GradientStop s2{};
            s2.Offset(1.0);
            s2.Color(isPeak ? ColorHelper::FromArgb(0xFF, 0x4D, 0x6F, 0xD6) : ColorHelper::FromArgb(0xFF, 0x3D, 0x56, 0xA8));
            brush.GradientStops().Append(s0);
            brush.GradientStops().Append(s1);
            brush.GradientStops().Append(s2);
            return brush;
        };
        const auto zeroDotBrush = SolidColorBrush{ ColorHelper::FromArgb(0x40, 0x94, 0xA3, 0xB8) };

        for (size_t i = 0; i < bucketCount; ++i)
        {
            ColumnDefinition col{};
            col.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            barChartGrid.ColumnDefinitions().Append(col);

            const auto& bucket = _usageRange7d ? snap.Buckets7d[i] : snap.Buckets24h[i];
            const auto val = values[i];
            Grid barSlot{};
            barSlot.Background(transparentBg);
            Grid::SetColumn(barSlot, gsl::narrow_cast<int32_t>(i));

            const auto tipText = fmt::format(L"{} · {} tokens (Claude {} · Codex {} · AGY {})",
                                             bucket.DateLabel.empty() ? bucket.Label : bucket.DateLabel,
                                             WorkspaceUsageInspector::FormatTokens(val),
                                             WorkspaceUsageInspector::FormatTokens(bucket.ClaudeTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.CodexTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.AgyTokens));
            ToolTipService::SetToolTip(barSlot, box_value(winrt::hstring{ tipText }));

            if (val == 0 || maxVal == 0)
            {
                Border dot{};
                dot.Width(_usageRange7d ? 10.0 : 5.0);
                dot.Height(3.0);
                dot.CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
                dot.HorizontalAlignment(HorizontalAlignment::Center);
                dot.VerticalAlignment(VerticalAlignment::Bottom);
                dot.Background(zeroDotBrush);
                barSlot.Children().Append(dot);
            }
            else
            {
                const double pct = std::clamp(static_cast<double>(val) * 100.0 / static_cast<double>(maxVal), 8.0, 100.0);
                RowDefinition emptyRow{};
                emptyRow.Height(GridLengthHelper::FromValueAndType(std::max(0.0, 100.0 - pct), GridUnitType::Star));
                RowDefinition fillRow{};
                fillRow.Height(GridLengthHelper::FromValueAndType(pct, GridUnitType::Star));
                barSlot.RowDefinitions().Append(emptyRow);
                barSlot.RowDefinitions().Append(fillRow);

                Border pill{};
                pill.MaxWidth(_usageRange7d ? 22.0 : 10.0);
                pill.HorizontalAlignment(HorizontalAlignment::Stretch);
                pill.VerticalAlignment(VerticalAlignment::Stretch);
                pill.Margin({ 1.5, 0.0, 1.5, 0.0 });
                pill.CornerRadius({ 5.0, 5.0, 2.0, 2.0 });
                pill.Background(makeBarBrush(i == peakIdx));
                Grid::SetRow(pill, 1);
                barSlot.Children().Append(pill);
            }
            barChartGrid.Children().Append(barSlot);
        }

        // Sparse x-axis labels
        const std::vector<size_t> axisIndices = _usageRange7d ?
                                                    std::vector<size_t>{ 0, 1, 2, 3, 4, 5, 6 } :
                                                    std::vector<size_t>{ 0, 6, 12, 18, 23 };
        for (size_t idx = 0; idx < axisIndices.size(); ++idx)
        {
            ColumnDefinition col{};
            col.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            axisGrid.ColumnDefinitions().Append(col);

            const auto& bucket = _usageRange7d ? snap.Buckets7d[axisIndices[idx]] : snap.Buckets24h[axisIndices[idx]];
            TextBlock label{};
            label.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
            label.FontSize(10.0);
            label.Foreground(mutedFg);
            label.Text(bucket.Label);
            label.HorizontalAlignment(idx == 0 ? HorizontalAlignment::Left :
                                      idx + 1 == axisIndices.size() ? HorizontalAlignment::Right :
                                                                      HorizontalAlignment::Center);
            Grid::SetColumn(label, gsl::narrow_cast<int32_t>(idx));
            axisGrid.Children().Append(label);
        }

        // Build By Model list
        UsageByModelKickerText().Text(RS_(L"UsageOverlay_ByModel"));
        const auto modelsPanel = UsageModelsListPanel();
        modelsPanel.Children().Clear();

        const auto& rawModels = _usageRange7d ? snap.Models7d : snap.Models24h;
        std::vector<const UsageModelEntry*> filteredModels;
        uint64_t maxModelTokens = 0;
        for (const auto& entry : rawModels)
        {
            if (_usageProviderFilter == L"all" || entry.Provider == _usageProviderFilter)
            {
                filteredModels.push_back(&entry);
                maxModelTokens = std::max(maxModelTokens, entry.TotalTokens);
                if (filteredModels.size() >= 6)
                {
                    break;
                }
            }
        }

        UsageModelCountText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ModelCount", filteredModels.size()) });
        if (filteredModels.empty())
        {
            TextBlock emptyText{};
            emptyText.Text(RS_(L"UsageOverlay_NoModels"));
            emptyText.FontSize(11.5);
            emptyText.Foreground(mutedFg);
            emptyText.Margin({ 0.0, 28.0, 0.0, 0.0 });
            emptyText.HorizontalAlignment(HorizontalAlignment::Center);
            modelsPanel.Children().Append(emptyText);
        }
        else
        {
            const auto trackBg = SolidColorBrush{ ColorHelper::FromArgb(0x12, 0xFF, 0xFF, 0xFF) };
            const auto secondaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x98, 0xA2, 0xB3) };

            for (size_t i = 0; i < filteredModels.size(); ++i)
            {
                const auto& m = *filteredModels[i];
                Color swatchColor = ColorHelper::FromArgb(0xFF, 0x7A, 0xA2, 0xF7);
                if (m.Provider == L"claude")
                {
                    swatchColor = (i == 0) ? ColorHelper::FromArgb(0xFF, 0xE0, 0x82, 0x56) : ColorHelper::FromArgb(0xFF, 0xE7, 0xA3, 0x4B);
                }
                else if (m.Provider == L"codex")
                {
                    swatchColor = ColorHelper::FromArgb(0xFF, 0x3D, 0xDC, 0x97);
                }
                const auto swatchBrush = SolidColorBrush{ swatchColor };

                StackPanel row{};
                row.Spacing(4.0);
                const auto modelTip = fmt::format(L"{} ({})\nIn: {} · Out: {} · Cache: {} · Est. {}",
                                                  m.Model,
                                                  m.Provider,
                                                  WorkspaceUsageInspector::FormatTokens(m.InputTokens),
                                                  WorkspaceUsageInspector::FormatTokens(m.OutputTokens),
                                                  WorkspaceUsageInspector::FormatTokens(m.CacheReadTokens),
                                                  WorkspaceUsageInspector::FormatUsd(m.EstimatedCostUsd));
                ToolTipService::SetToolTip(row, box_value(winrt::hstring{ modelTip }));

                Grid head{};
                ColumnDefinition c0{};
                c0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                ColumnDefinition c1{};
                c1.Width(GridLengthHelper::Auto());
                head.ColumnDefinitions().Append(c0);
                head.ColumnDefinitions().Append(c1);

                StackPanel nameWrap{};
                nameWrap.Orientation(Orientation::Horizontal);
                nameWrap.Spacing(7.0);
                Border swatch{};
                swatch.Width(8.0);
                swatch.Height(8.0);
                swatch.CornerRadius({ 2.5, 2.5, 2.5, 2.5 });
                swatch.VerticalAlignment(VerticalAlignment::Center);
                swatch.Background(swatchBrush);
                TextBlock nameText{};
                nameText.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
                nameText.FontSize(11.5);
                nameText.Foreground(primaryFg);
                nameText.Text(m.Model);
                nameText.TextTrimming(TextTrimming::CharacterEllipsis);
                nameWrap.Children().Append(swatch);
                nameWrap.Children().Append(nameText);
                Grid::SetColumn(nameWrap, 0);

                TextBlock valText{};
                valText.FontFamily(Windows::UI::Xaml::Media::FontFamily{ L"Consolas" });
                valText.FontSize(11.5);
                valText.FontWeight(FontWeights::SemiBold());
                valText.Foreground(secondaryFg);
                valText.Text(WorkspaceUsageInspector::FormatTokens(m.TotalTokens));
                Grid::SetColumn(valText, 1);

                head.Children().Append(nameWrap);
                head.Children().Append(valText);

                const double pct = maxModelTokens > 0 ? std::clamp(static_cast<double>(m.TotalTokens) * 100.0 / static_cast<double>(maxModelTokens), 4.0, 100.0) : 0.0;
                Grid track{};
                track.Height(4.0);
                track.CornerRadius({ 2.0, 2.0, 2.0, 2.0 });
                track.Background(trackBg);
                ColumnDefinition fCol{};
                fCol.Width(GridLengthHelper::FromValueAndType(pct, GridUnitType::Star));
                ColumnDefinition rCol{};
                rCol.Width(GridLengthHelper::FromValueAndType(std::max(0.0, 100.0 - pct), GridUnitType::Star));
                track.ColumnDefinitions().Append(fCol);
                track.ColumnDefinitions().Append(rCol);
                Border fill{};
                fill.CornerRadius({ 2.0, 2.0, 2.0, 2.0 });
                fill.Background(swatchBrush);
                Grid::SetColumn(fill, 0);
                track.Children().Append(fill);

                row.Children().Append(head);
                row.Children().Append(track);
                modelsPanel.Children().Append(row);
            }
        }

        const auto setBarPct = [](const ColumnDefinition& fillCol, const ColumnDefinition& restCol, const double pct) {
            const auto clamped = std::clamp(pct, 0.0, 100.0);
            fillCol.Width(GridLengthHelper::FromValueAndType(clamped, GridUnitType::Star));
            restCol.Width(GridLengthHelper::FromValueAndType(100.0 - clamped, GridUnitType::Star));
        };

        // Bottom Card 1: Claude
        UsageClaudeBadgeText().Text(RS_(L"UsageOverlay_BadgeEstimate"));
        UsageClaudeUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(snap.Claude.UpdatedAtMs, snap.GeneratedAtMs));
        UsageClaudeCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
        setBarPct(UsageClaudeCacheFillCol(), UsageClaudeCacheRestCol(), static_cast<double>(snap.Claude.CacheHitPercent));
        UsageClaudeCachePctText().Text(fmt::format(L"{}%", snap.Claude.CacheHitPercent));
        UsageClaudeCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageClaudeCostText().Text(WorkspaceUsageInspector::FormatUsd(snap.Claude.EstimatedCostWeekUsd));
        UsageClaudeTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageClaudeTokensText().Text(fmt::format(L"{} / {}",
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.Last24hTokens),
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.WeekTokens)));

        // Bottom Card 2: Codex
        const bool hasLiveCodexQuota = snap.Codex.SecondaryLimit.Valid || snap.Codex.PrimaryLimit.Valid;
        UsageCodexBadgeText().Text(hasLiveCodexQuota ? RS_(L"UsageOverlay_BadgeLiveQuota") : RS_(L"UsageOverlay_BadgeEstimate"));
        const auto codexAgeTs = snap.Codex.RateLimitsUpdatedAtMs > 0 ? snap.Codex.RateLimitsUpdatedAtMs : snap.Codex.UpdatedAtMs;
        UsageCodexUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(codexAgeTs, snap.GeneratedAtMs));

        UsageCodexWeeklyRow().Visibility(snap.Codex.SecondaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.SecondaryLimit.Valid)
        {
            UsageCodexWeeklyLabel().Text(RS_(L"UsageOverlay_WeeklyQuota"));
            setBarPct(UsageCodexWeeklyFillCol(), UsageCodexWeeklyRestCol(), snap.Codex.SecondaryLimit.UsedPercent);
            UsageCodexWeeklyPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Codex.SecondaryLimit.UsedPercent))));
            UsageCodexWeeklyResetText().Text(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.SecondaryLimit.ResetsAtMs, snap.GeneratedAtMs));
        }
        UsageCodex5hRow().Visibility(snap.Codex.PrimaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.PrimaryLimit.Valid)
        {
            UsageCodex5hLabel().Text(RS_(L"UsageOverlay_Window5h"));
            setBarPct(UsageCodex5hFillCol(), UsageCodex5hRestCol(), snap.Codex.PrimaryLimit.UsedPercent);
            UsageCodex5hPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Codex.PrimaryLimit.UsedPercent))));
            UsageCodex5hResetText().Text(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.PrimaryLimit.ResetsAtMs, snap.GeneratedAtMs));
        }
        UsageCodexCacheFallbackRow().Visibility(hasLiveCodexQuota ? Visibility::Collapsed : Visibility::Visible);
        if (!hasLiveCodexQuota)
        {
            UsageCodexCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
            setBarPct(UsageCodexCacheFillCol(), UsageCodexCacheRestCol(), static_cast<double>(snap.Codex.CacheHitPercent));
            UsageCodexCachePctText().Text(fmt::format(L"{}%", snap.Codex.CacheHitPercent));
        }
        UsageCodexCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageCodexCostText().Text(fmt::format(L"{} · {}",
                                              WorkspaceUsageInspector::FormatUsd(snap.Codex.EstimatedCostWeekUsd),
                                              WorkspaceUsageInspector::FormatTokens(snap.Codex.WeekTokens)));

        // Bottom Card 3: Antigravity
        UsageAgyBadgeText().Text(RS_(L"UsageOverlay_BadgeLocal"));
        UsageAgyUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(snap.Agy.UpdatedAtMs, snap.GeneratedAtMs));
        UsageAgyCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
        setBarPct(UsageAgyCacheFillCol(), UsageAgyCacheRestCol(), static_cast<double>(snap.Agy.CacheHitPercent));
        UsageAgyCachePctText().Text(fmt::format(L"{}%", snap.Agy.CacheHitPercent));
        UsageAgyActivityLabel().Text(RS_(L"UsageOverlay_Activity7d"));
        UsageAgyActivityText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ActivityFormat", snap.Agy.Turns7d, snap.Agy.Sessions7d) });
        UsageAgyTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageAgyTokensText().Text(fmt::format(L"{} / {}",
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.Last24hTokens),
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.WeekTokens)));

        // Footer Strip
        UsageFooterSourceText().Text(RS_(L"UsageOverlay_FooterSource"));
        UsageFooterTotalText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_FooterTotal",
                                                           WorkspaceUsageInspector::FormatUsd(snap.TotalEstimatedCostWeekUsd),
                                                           snap.TotalCacheHitPercent) });
    }

    void TerminalPage::_UsageOverlayBackdrop_PointerPressed(const IInspectable&, const Windows::UI::Xaml::Input::PointerRoutedEventArgs& args)
    {
        if (!args.Handled())
        {
            _SetUsageOverlayOpen(false);
            args.Handled(true);
        }
    }

    void TerminalPage::_UsageOverlayCard_PointerPressed(const IInspectable&, const Windows::UI::Xaml::Input::PointerRoutedEventArgs& args)
    {
        args.Handled(true);
    }

    void TerminalPage::_UsageOverlay_KeyDown(const IInspectable&, const Windows::UI::Xaml::Input::KeyRoutedEventArgs& args)
    {
        if (args.Key() == VirtualKey::Escape)
        {
            _SetUsageOverlayOpen(false);
            args.Handled(true);
        }
    }

    void TerminalPage::_UsageRefresh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _RefreshUsageOverlayAsync(true);
    }

    void TerminalPage::_UsageClose_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _SetUsageOverlayOpen(false);
    }

    void TerminalPage::_UsageRange1d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange7d = false;
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageRange7d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange7d = true;
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterAll_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"all";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterClaude_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"claude";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterCodex_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"codex";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageFilterAgy_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"agy";
        _RenderUsageOverlay();
    }
}
