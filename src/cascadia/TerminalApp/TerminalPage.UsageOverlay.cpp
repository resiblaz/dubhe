// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "TerminalPage.h"
#include "WorkspaceFeatureSet.h"
#include "CommandPalette.h"
#include "WorkspaceLiveQuota.h"
#include "AgyAccountStore.h"
#include "AgyQuota.h"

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
        std::filesystem::path usageIndexCachePath() noexcept
        {
            try
            {
                const auto settingsDir = CascadiaSettings::SettingsDirectory();
                if (!settingsDir.empty())
                {
                    return std::filesystem::path{ std::wstring_view{ settingsDir } } / L"usage-index-v1.json";
                }
            }
            catch (...)
            {
            }
            return WorkspaceUsageInspector::DefaultIndexCachePath();
        }

        void applyLiveQuotaToProvider(UsageProviderSummary& target,
                                      const std::optional<WorkspaceLiveQuota::LiveQuotaResult>& live)
        {
            if (!live.has_value() || !live->Valid)
            {
                return;
            }
            if (!live->PlanLabel.empty())
            {
                target.PlanLabel = live->PlanLabel;
            }
            if (live->UpdatedAtMs >= target.RateLimitsUpdatedAtMs)
            {
                if (live->PrimaryLimit.Valid)
                {
                    target.PrimaryLimit = live->PrimaryLimit;
                }
                if (live->SecondaryLimit.Valid)
                {
                    target.SecondaryLimit = live->SecondaryLimit;
                }
                target.RateLimitsUpdatedAtMs = live->UpdatedAtMs;
                target.RateLimitsFromLiveRpc = true;
            }
        }

        LinearGradientBrush makeHorizontalGradient(const Color startColor, const Color endColor)
        {
            LinearGradientBrush brush{};
            brush.StartPoint({ 0.0, 0.0 });
            brush.EndPoint({ 1.0, 0.0 });
            GradientStop s0{};
            s0.Offset(0.0);
            s0.Color(startColor);
            GradientStop s1{};
            s1.Offset(1.0);
            s1.Color(endColor);
            brush.GradientStops().Append(s0);
            brush.GradientStops().Append(s1);
            return brush;
        }
    }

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
            if (til::equals_insensitive_ascii(raw, L"0") ||
                til::equals_insensitive_ascii(raw, L"false") ||
                til::equals_insensitive_ascii(raw, L"no") ||
                til::equals_insensitive_ascii(raw, L"off"))
            {
                return false;
            }
            if (til::equals_insensitive_ascii(raw, L"1") ||
                til::equals_insensitive_ascii(raw, L"true") ||
                til::equals_insensitive_ascii(raw, L"yes") ||
                til::equals_insensitive_ascii(raw, L"on"))
            {
                return true;
            }
        }

        return true;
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
            _RefreshUsageOverlayAsync(true, false);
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

    safe_void_coroutine TerminalPage::_RefreshUsageOverlayAsync(const bool updateOverlayUi, const bool forceLiveQuota)
    {
        if (!_desktopUsageFeatureEnabled)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        const auto generation = ++_usageRefreshGeneration;
        const auto cachePath = usageIndexCachePath();

        // Phase 1: fast local incremental scan + already-cached live quotas (zero external CLI spawn).
        co_await winrt::resume_background();
        auto snapshot = WorkspaceUsageInspector::InspectCurrentUser(cachePath);
        applyLiveQuotaToProvider(snapshot.Codex, WorkspaceLiveQuota::CachedCodexQuota());
        if (!snapshot.Claude.IsThirdPartyEndpoint)
        {
            applyLiveQuotaToProvider(snapshot.Claude, WorkspaceLiveQuota::CachedClaudeQuota());
        }

        std::optional<::TerminalApp::AgyAccounts::AccountList> agyAccounts;
        if (updateOverlayUi)
        {
            try
            {
                if (const auto provider = ::TerminalApp::AgyAccounts::SharedAccountProvider())
                {
                    agyAccounts = provider->List();
                }
            }
            catch (...)
            {
            }
        }
        const bool claudeThirdParty = snapshot.Claude.IsThirdPartyEndpoint;

        co_await wil::resume_foreground(dispatcher);

        bool shouldRunPhase2 = false;
        if (const auto page = weakThis.get())
        {
            if (generation != page->_usageRefreshGeneration)
            {
                co_return;
            }
            page->_usageSnapshot = std::move(snapshot);
            if (const auto palette = page->CommandPaletteElement(); palette && palette.Visibility() == Visibility::Visible)
            {
                winrt::get_self<implementation::CommandPalette>(palette)->RefreshQuickJumpPreview();
            }
            if (agyAccounts.has_value())
            {
                page->_usageAgyAccounts = std::move(agyAccounts);
            }
            if (page->_workspaceSidebar)
            {
                const auto sidebarImpl = winrt::get_self<implementation::WorkspaceSidebar>(page->_workspaceSidebar);
                if (page->_usageSnapshot.TotalLast24hTokens > 0)
                {
                    sidebarImpl->UpdateUsageFooterSummary(winrt::hstring{ RS_fmt(L"WorkspaceSidebar_UsageSummary24h", WorkspaceUsageInspector::FormatTokens(page->_usageSnapshot.TotalLast24hTokens)) });
                }
                else
                {
                    sidebarImpl->UpdateUsageFooterSummary({});
                }
            }
            if (updateOverlayUi && page->_usageOverlayLoaded && page->_usageOverlayOpen)
            {
                page->_RenderUsageOverlay();
                shouldRunPhase2 = true;
            }
        }
        else
        {
            co_return;
        }

        // Phase 2: non-blocking live quota refresh ONLY while the overlay is still open (never on sidebar startup or after close).
        if (!shouldRunPhase2)
        {
            co_return;
        }

        co_await winrt::resume_background();
        const auto refreshedCodex = WorkspaceLiveQuota::RefreshCodexLiveQuota(forceLiveQuota);
        std::optional<WorkspaceLiveQuota::LiveQuotaResult> refreshedClaude;
        if (forceLiveQuota && !claudeThirdParty)
        {
            refreshedClaude = WorkspaceLiveQuota::RefreshClaudeLiveQuota(false, true);
        }
        std::optional<::TerminalApp::AgyAccounts::AccountList> refreshedAgy;
        if (forceLiveQuota)
        {
            try
            {
                if (const auto provider = ::TerminalApp::AgyAccounts::SharedAccountProvider())
                {
                    const auto list = provider->List();
                    if (list.Current.has_value() && !list.Current->empty())
                    {
                        (void)provider->RefreshQuota(*list.Current);
                    }
                    refreshedAgy = provider->List();
                }
            }
            catch (...)
            {
            }
        }

        co_await wil::resume_foreground(dispatcher);

        if (const auto page = weakThis.get())
        {
            if (generation != page->_usageRefreshGeneration)
            {
                co_return;
            }
            bool changed = false;
            if (refreshedCodex.has_value() && refreshedCodex->Valid)
            {
                applyLiveQuotaToProvider(page->_usageSnapshot.Codex, refreshedCodex);
                changed = true;
            }
            if (refreshedClaude.has_value() && refreshedClaude->Valid && !page->_usageSnapshot.Claude.IsThirdPartyEndpoint)
            {
                applyLiveQuotaToProvider(page->_usageSnapshot.Claude, refreshedClaude);
                changed = true;
            }
            if (refreshedAgy.has_value())
            {
                page->_usageAgyAccounts = std::move(refreshedAgy);
                changed = true;
            }
            if (changed && page->_usageOverlayLoaded && page->_usageOverlayOpen)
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
        const bool is24h = _usageRange == L"24h";
        const bool is7d = _usageRange == L"7d";
        const bool is30d = _usageRange == L"30d";

        const auto activePillBg = SolidColorBrush{ ColorHelper::FromArgb(0x20, 0xFF, 0xFF, 0xFF) };
        const auto transparentBg = SolidColorBrush{ Colors::Transparent() };
        const auto primaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0xEE, 0xF2, 0xF8) };
        const auto secondaryFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x98, 0xA2, 0xB3) };
        const auto mutedFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x66, 0x70, 0x85) };
        const auto warnBadgeBg = SolidColorBrush{ ColorHelper::FromArgb(0x29, 0xF5, 0x9E, 0x0B) };
        const auto warnBadgeBorder = SolidColorBrush{ ColorHelper::FromArgb(0x73, 0xF5, 0x9E, 0x0B) };
        const auto warnBadgeFg = SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0xFC, 0xD3, 0x4D) };
        const auto warnBarBrush = makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0xF5, 0x9E, 0x0B), ColorHelper::FromArgb(0xFF, 0xF8, 0x71, 0x71));

        const auto styleToggle = [&](const Button& btn, const bool active) {
            btn.Background(active ? activePillBg : transparentBg);
            btn.Foreground(active ? primaryFg : mutedFg);
        };

        UsageTitleText().Text(RS_(L"UsageOverlay_Title"));
        UsageFilterAllButton().Content(box_value(RS_(L"UsageOverlay_FilterAll")));
        styleToggle(UsageRange1dButton(), is24h);
        styleToggle(UsageRange7dButton(), is7d);
        styleToggle(UsageRange30dButton(), is30d);
        styleToggle(UsageFilterAllButton(), _usageProviderFilter == L"all");
        styleToggle(UsageFilterClaudeButton(), _usageProviderFilter == L"claude");
        styleToggle(UsageFilterCodexButton(), _usageProviderFilter == L"codex");
        styleToggle(UsageFilterAgyButton(), _usageProviderFilter == L"agy");
        styleToggle(UsageFilterDshButton(), _usageProviderFilter == L"dsh");

        // Highlight active provider card cleanly
        const auto applyCardFocus = [&](const Border& card, const std::wstring_view cardProvider) {
            const bool focused = _usageProviderFilter == L"all" || _usageProviderFilter == cardProvider;
            card.Opacity(focused ? 1.0 : 0.45);
        };
        applyCardFocus(UsageClaudeCardBorder(), L"claude");
        applyCardFocus(UsageCodexCardBorder(), L"codex");
        applyCardFocus(UsageAgyCardBorder(), L"agy");
        applyCardFocus(UsageDshCardBorder(), L"dsh");

        UsageTokensKickerText().Text(is30d ? RS_(L"UsageOverlay_TokensLast30d") :
                                     is7d  ? RS_(L"UsageOverlay_TokensLast7d") :
                                             RS_(L"UsageOverlay_TokensLast24h"));

        const auto activeBreakdown = snap.BreakdownFor(_usageRange, _usageProviderFilter);
        const std::wstring scopeLabel = _usageProviderFilter == L"all"    ? L"4 agents" :
                                        _usageProviderFilter == L"claude" ? L"CLAUDE" :
                                        _usageProviderFilter == L"codex"  ? L"CODEX" :
                                        _usageProviderFilter == L"dsh"    ? L"DSH" :
                                                                            L"AGY";
        UsageScopeBadgeText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ScopeWithCache", scopeLabel, activeBreakdown.CacheHitPercent()) });

        // Build bar chart from 24h, 7d, or 30d buckets
        const auto barChartGrid = UsageBarChartGrid();
        const auto axisGrid = UsageChartAxisGrid();
        barChartGrid.Children().Clear();
        barChartGrid.ColumnDefinitions().Clear();
        axisGrid.Children().Clear();
        axisGrid.ColumnDefinitions().Clear();

        const size_t bucketCount = is30d ? snap.Buckets30d.size() :
                                   is7d  ? snap.Buckets7d.size() :
                                           snap.Buckets24h.size();
        const auto bucketAt = [&](const size_t idx) -> const UsageTimeBucket& {
            if (is30d)
            {
                return snap.Buckets30d[idx];
            }
            if (is7d)
            {
                return snap.Buckets7d[idx];
            }
            return snap.Buckets24h[idx];
        };

        std::vector<uint64_t> values(bucketCount, 0);
        uint64_t totalWindowTokens = 0;
        uint64_t maxVal = 0;
        size_t peakIdx = 0;
        for (size_t i = 0; i < bucketCount; ++i)
        {
            const auto v = bucketAt(i).TokensForProvider(_usageProviderFilter);
            values[i] = v;
            totalWindowTokens += v;
            if (v > maxVal)
            {
                maxVal = v;
                peakIdx = i;
            }
        }

        const auto heroTotal = activeBreakdown.TotalTokens > 0 ? activeBreakdown.TotalTokens : totalWindowTokens;
        UsageHeroTokensText().Text(WorkspaceUsageInspector::FormatTokens(heroTotal));
        UsageHeroCostText().Text(fmt::format(L"~{}", WorkspaceUsageInspector::FormatUsd(activeBreakdown.EstimatedCostUsd)));

        const auto& peakBucket = bucketAt(peakIdx);
        const auto peakLabel = !peakBucket.DateLabel.empty() ? peakBucket.DateLabel :
                               !peakBucket.Label.empty()     ? peakBucket.Label :
                                                               std::wstring{ L"--" };
        UsagePeakSubtitleText().Text(winrt::hstring{ RS_fmt(is24h ? L"UsageOverlay_PeakHour" : L"UsageOverlay_PeakDay",
                                                            peakLabel,
                                                            WorkspaceUsageInspector::FormatTokens(maxVal)) });

        // 4-part token breakdown bar (Uncached Input / Cache Read / Visible Output / Reasoning)
        const auto bdTotal = activeBreakdown.TotalTokens;
        if (bdTotal > 0)
        {
            const auto pct = [&](const uint64_t part) noexcept {
                if (part == 0)
                {
                    return 0.0;
                }
                return std::max(1.5, static_cast<double>(part) * 100.0 / static_cast<double>(bdTotal));
            };
            UsageBreakdownInCol().Width(GridLengthHelper::FromValueAndType(pct(activeBreakdown.UncachedInputTokens()), GridUnitType::Star));
            UsageBreakdownCacheCol().Width(GridLengthHelper::FromValueAndType(pct(activeBreakdown.CacheReadTokens), GridUnitType::Star));
            UsageBreakdownOutCol().Width(GridLengthHelper::FromValueAndType(pct(activeBreakdown.OutputTokens), GridUnitType::Star));
            UsageBreakdownReasonCol().Width(GridLengthHelper::FromValueAndType(pct(activeBreakdown.ReasoningTokens), GridUnitType::Star));
            UsageBreakdownEmptyCol().Width(GridLengthHelper::FromValueAndType(0.0, GridUnitType::Star));
        }
        else
        {
            UsageBreakdownInCol().Width(GridLengthHelper::FromValueAndType(0.0, GridUnitType::Star));
            UsageBreakdownCacheCol().Width(GridLengthHelper::FromValueAndType(0.0, GridUnitType::Star));
            UsageBreakdownOutCol().Width(GridLengthHelper::FromValueAndType(0.0, GridUnitType::Star));
            UsageBreakdownReasonCol().Width(GridLengthHelper::FromValueAndType(0.0, GridUnitType::Star));
            UsageBreakdownEmptyCol().Width(GridLengthHelper::FromValueAndType(100.0, GridUnitType::Star));
        }
        UsageBreakdownLegendText().Text(winrt::hstring{ RS_fmt(
            L"UsageOverlay_BreakdownLegend",
            WorkspaceUsageInspector::FormatTokens(activeBreakdown.UncachedInputTokens()),
            WorkspaceUsageInspector::FormatTokens(activeBreakdown.CacheReadTokens),
            WorkspaceUsageInspector::FormatTokens(activeBreakdown.OutputTokens),
            WorkspaceUsageInspector::FormatTokens(activeBreakdown.ReasoningTokens)) });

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

            const auto& bucket = bucketAt(i);
            const auto val = values[i];
            Grid barSlot{};
            barSlot.Background(transparentBg);
            Grid::SetColumn(barSlot, gsl::narrow_cast<int32_t>(i));

            const auto tipText = fmt::format(L"{} · {} tokens (Claude {} · Codex {} · AGY {} · DSH {})",
                                             bucket.DateLabel.empty() ? bucket.Label : bucket.DateLabel,
                                             WorkspaceUsageInspector::FormatTokens(val),
                                             WorkspaceUsageInspector::FormatTokens(bucket.ClaudeTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.CodexTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.AgyTokens),
                                             WorkspaceUsageInspector::FormatTokens(bucket.DshTokens));
            ToolTipService::SetToolTip(barSlot, box_value(winrt::hstring{ tipText }));

            if (val == 0 || maxVal == 0)
            {
                Border dot{};
                dot.Width(is7d ? 10.0 : (is30d ? 4.0 : 5.0));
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
                pill.MaxWidth(is7d ? 22.0 : (is30d ? 8.0 : 10.0));
                pill.HorizontalAlignment(HorizontalAlignment::Stretch);
                pill.VerticalAlignment(VerticalAlignment::Stretch);
                pill.Margin({ is30d ? 1.0 : 1.5, 0.0, is30d ? 1.0 : 1.5, 0.0 });
                pill.CornerRadius({ 4.0, 4.0, 1.5, 1.5 });
                pill.Background(makeBarBrush(i == peakIdx));
                Grid::SetRow(pill, 1);
                barSlot.Children().Append(pill);
            }
            barChartGrid.Children().Append(barSlot);
        }

        // Sparse x-axis labels
        const std::vector<size_t> axisIndices = is30d ? std::vector<size_t>{ 0, 7, 14, 21, 29 } :
                                                is7d  ? std::vector<size_t>{ 0, 1, 2, 3, 4, 5, 6 } :
                                                        std::vector<size_t>{ 0, 6, 12, 18, 23 };
        for (size_t idx = 0; idx < axisIndices.size(); ++idx)
        {
            ColumnDefinition col{};
            col.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            axisGrid.ColumnDefinitions().Append(col);

            const auto& bucket = bucketAt(axisIndices[idx]);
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

        const auto& rawModels = is30d ? snap.Models30d :
                                is7d  ? snap.Models7d :
                                        snap.Models24h;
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
                else if (m.Provider == L"dsh")
                {
                    swatchColor = ColorHelper::FromArgb(0xFF, 0x4B, 0x6F, 0xFF);
                }
                const auto swatchBrush = SolidColorBrush{ swatchColor };

                StackPanel row{};
                row.Spacing(3.0);
                const auto modelTip = fmt::format(L"{} ({})\nIn: {} · Cache: {} ({}%) · Out: {} · Think: {} · Est. {}",
                                                  m.Model,
                                                  m.Provider,
                                                  WorkspaceUsageInspector::FormatTokens(m.UncachedInputTokens()),
                                                  WorkspaceUsageInspector::FormatTokens(m.CacheReadTokens),
                                                  m.CacheHitPercent(),
                                                  WorkspaceUsageInspector::FormatTokens(m.OutputTokens),
                                                  WorkspaceUsageInspector::FormatTokens(m.ReasoningTokens),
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
                valText.FontSize(11.0);
                valText.FontWeight(FontWeights::SemiBold());
                valText.Foreground(secondaryFg);
                valText.Text(fmt::format(L"{} · {}", WorkspaceUsageInspector::FormatTokens(m.TotalTokens), WorkspaceUsageInspector::FormatUsd(m.EstimatedCostUsd)));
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

        // -----------------------------------------------------------------
        // Bottom Card 1: Claude Code
        // -----------------------------------------------------------------
        const bool hasLiveClaudeQuota = !snap.Claude.IsThirdPartyEndpoint &&
                                        (snap.Claude.PrimaryLimit.Valid || snap.Claude.SecondaryLimit.Valid);
        const bool claudeLowQuota = hasLiveClaudeQuota &&
                                    ((snap.Claude.PrimaryLimit.Valid && snap.Claude.PrimaryLimit.UsedPercent >= 80.0) ||
                                     (snap.Claude.SecondaryLimit.Valid && snap.Claude.SecondaryLimit.UsedPercent >= 80.0));
        if (claudeLowQuota)
        {
            UsageClaudeBadgeBorder().Background(warnBadgeBg);
            UsageClaudeBadgeBorder().BorderBrush(warnBadgeBorder);
            UsageClaudeBadgeText().Foreground(warnBadgeFg);
            UsageClaudeBadgeText().Text(RS_(L"UsageOverlay_BadgeLowQuota"));
        }
        else
        {
            UsageClaudeBadgeBorder().Background(SolidColorBrush{ ColorHelper::FromArgb(0x29, 0xE0, 0x82, 0x56) });
            UsageClaudeBadgeBorder().BorderBrush(SolidColorBrush{ ColorHelper::FromArgb(0x4D, 0xE0, 0x82, 0x56) });
            UsageClaudeBadgeText().Foreground(SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0xF0, 0xA4, 0x7C) });
            if (snap.Claude.IsThirdPartyEndpoint && !snap.Claude.ApiEndpointLabel.empty())
            {
                UsageClaudeBadgeText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_BadgeThirdPartyApi", snap.Claude.ApiEndpointLabel) });
            }
            else if (hasLiveClaudeQuota)
            {
                UsageClaudeBadgeText().Text(RS_(L"UsageOverlay_BadgeLiveQuota"));
            }
            else
            {
                UsageClaudeBadgeText().Text(RS_(L"UsageOverlay_BadgeEstimate"));
            }
        }

        const auto claudeAgeTs = hasLiveClaudeQuota && snap.Claude.RateLimitsUpdatedAtMs > 0 ?
                                     snap.Claude.RateLimitsUpdatedAtMs :
                                     snap.Claude.UpdatedAtMs;
        UsageClaudeUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(claudeAgeTs, snap.GeneratedAtMs));

        UsageClaude5hRow().Visibility(hasLiveClaudeQuota && snap.Claude.PrimaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (hasLiveClaudeQuota && snap.Claude.PrimaryLimit.Valid)
        {
            UsageClaude5hLabel().Text(RS_(L"UsageOverlay_Window5h"));
            setBarPct(UsageClaude5hFillCol(), UsageClaude5hRestCol(), snap.Claude.PrimaryLimit.UsedPercent);
            UsageClaude5hFillBar().Background(snap.Claude.PrimaryLimit.UsedPercent >= 80.0 ?
                                                  static_cast<Brush>(warnBarBrush) :
                                                  static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0xE0, 0x82, 0x56), ColorHelper::FromArgb(0xFF, 0xEA, 0xB3, 0x67))));
            UsageClaude5hPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Claude.PrimaryLimit.UsedPercent))));
        }

        UsageClaude7dRow().Visibility(hasLiveClaudeQuota && snap.Claude.SecondaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (hasLiveClaudeQuota && snap.Claude.SecondaryLimit.Valid)
        {
            UsageClaude7dLabel().Text(RS_(L"UsageOverlay_WeeklyQuota"));
            setBarPct(UsageClaude7dFillCol(), UsageClaude7dRestCol(), snap.Claude.SecondaryLimit.UsedPercent);
            UsageClaude7dFillBar().Background(snap.Claude.SecondaryLimit.UsedPercent >= 80.0 ?
                                                  static_cast<Brush>(warnBarBrush) :
                                                  static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0xE0, 0x82, 0x56), ColorHelper::FromArgb(0xFF, 0xEA, 0xB3, 0x67))));
            UsageClaude7dPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Claude.SecondaryLimit.UsedPercent))));
        }

        UsageClaudeCacheRow().Visibility(hasLiveClaudeQuota ? Visibility::Collapsed : Visibility::Visible);
        if (!hasLiveClaudeQuota)
        {
            UsageClaudeCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
            setBarPct(UsageClaudeCacheFillCol(), UsageClaudeCacheRestCol(), static_cast<double>(snap.Claude.CacheHitPercent));
            UsageClaudeCachePctText().Text(fmt::format(L"{}%", snap.Claude.CacheHitPercent));
        }

        UsageClaudeEndpointText().Visibility(snap.Claude.IsThirdPartyEndpoint && !snap.Claude.ApiBaseUrlHost.empty() ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Claude.IsThirdPartyEndpoint && !snap.Claude.ApiBaseUrlHost.empty())
        {
            UsageClaudeEndpointText().Text(snap.Claude.ApiBaseUrlHost);
        }

        UsageClaudeCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageClaudeCostText().Text(WorkspaceUsageInspector::FormatUsd(snap.Claude.EstimatedCostWeekUsd));
        UsageClaudeTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageClaudeTokensText().Text(fmt::format(L"{} / {}",
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.Last24hTokens),
                                                 WorkspaceUsageInspector::FormatTokens(snap.Claude.WeekTokens)));

        // -----------------------------------------------------------------
        // Bottom Card 2: Codex
        // -----------------------------------------------------------------
        const bool hasLiveCodexQuota = snap.Codex.SecondaryLimit.Valid || snap.Codex.PrimaryLimit.Valid;
        const bool codexLowQuota = (snap.Codex.PrimaryLimit.Valid && snap.Codex.PrimaryLimit.UsedPercent >= 80.0) ||
                                   (snap.Codex.SecondaryLimit.Valid && snap.Codex.SecondaryLimit.UsedPercent >= 80.0);
        if (codexLowQuota)
        {
            UsageCodexBadgeBorder().Background(warnBadgeBg);
            UsageCodexBadgeBorder().BorderBrush(warnBadgeBorder);
            UsageCodexBadgeText().Foreground(warnBadgeFg);
            UsageCodexBadgeText().Text(RS_(L"UsageOverlay_BadgeLowQuota"));
        }
        else
        {
            UsageCodexBadgeBorder().Background(SolidColorBrush{ ColorHelper::FromArgb(0x24, 0x3D, 0xDC, 0x97) });
            UsageCodexBadgeBorder().BorderBrush(SolidColorBrush{ ColorHelper::FromArgb(0x47, 0x3D, 0xDC, 0x97) });
            UsageCodexBadgeText().Foreground(SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x6E, 0xE7, 0xB7) });
            UsageCodexBadgeText().Text(hasLiveCodexQuota ? RS_(L"UsageOverlay_BadgeLiveQuota") : RS_(L"UsageOverlay_BadgeEstimate"));
        }
        const auto codexAgeTs = snap.Codex.RateLimitsUpdatedAtMs > 0 ? snap.Codex.RateLimitsUpdatedAtMs : snap.Codex.UpdatedAtMs;
        UsageCodexUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(codexAgeTs, snap.GeneratedAtMs));

        UsageCodexWeeklyRow().Visibility(snap.Codex.SecondaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.SecondaryLimit.Valid)
        {
            UsageCodexWeeklyLabel().Text(RS_(L"UsageOverlay_WeeklyQuota"));
            setBarPct(UsageCodexWeeklyFillCol(), UsageCodexWeeklyRestCol(), snap.Codex.SecondaryLimit.UsedPercent);
            UsageCodexWeeklyFillBar().Background(snap.Codex.SecondaryLimit.UsedPercent >= 80.0 ?
                                                     static_cast<Brush>(warnBarBrush) :
                                                     static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0x6B, 0xA5, 0xF7), ColorHelper::FromArgb(0xFF, 0x93, 0xC5, 0xFD))));
            UsageCodexWeeklyPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(snap.Codex.SecondaryLimit.UsedPercent))));
            UsageCodexWeeklyResetText().Text(WorkspaceUsageInspector::FormatResetCountdown(snap.Codex.SecondaryLimit.ResetsAtMs, snap.GeneratedAtMs));
        }
        UsageCodex5hRow().Visibility(snap.Codex.PrimaryLimit.Valid ? Visibility::Visible : Visibility::Collapsed);
        if (snap.Codex.PrimaryLimit.Valid)
        {
            UsageCodex5hLabel().Text(RS_(L"UsageOverlay_Window5h"));
            setBarPct(UsageCodex5hFillCol(), UsageCodex5hRestCol(), snap.Codex.PrimaryLimit.UsedPercent);
            UsageCodex5hFillBar().Background(snap.Codex.PrimaryLimit.UsedPercent >= 80.0 ?
                                                 static_cast<Brush>(warnBarBrush) :
                                                 static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0x34, 0xD3, 0x99), ColorHelper::FromArgb(0xFF, 0x6E, 0xE7, 0xB7))));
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
        UsageCodexCostText().Text(fmt::format(L"{}% · {}", snap.Codex.CacheHitPercent, WorkspaceUsageInspector::FormatUsd(snap.Codex.EstimatedCostWeekUsd)));
        UsageCodexTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageCodexTokensText().Text(fmt::format(L"{} / {}",
                                                WorkspaceUsageInspector::FormatTokens(snap.Codex.Last24hTokens),
                                                WorkspaceUsageInspector::FormatTokens(snap.Codex.WeekTokens)));

        // -----------------------------------------------------------------
        // Bottom Card 3: Antigravity (AGY) — Connected to AgyAccountStore Live Quota
        // -----------------------------------------------------------------
        const ::TerminalApp::AgyAccounts::Account* activeAgyAccount = nullptr;
        if (_usageAgyAccounts.has_value() && _usageAgyAccounts->Current.has_value())
        {
            for (const auto& acct : _usageAgyAccounts->Accounts)
            {
                if (acct.Id == *_usageAgyAccounts->Current)
                {
                    activeAgyAccount = &acct;
                    break;
                }
            }
        }

        std::optional<double> agy5hRem;
        std::wstring agy5hReset;
        std::optional<double> agyWeeklyRem;
        std::wstring agyWeeklyReset;
        int64_t agyQuotaTs = 0;

        if (activeAgyAccount && activeAgyAccount->LastQuota.has_value())
        {
            agyQuotaTs = activeAgyAccount->LastQuota->QueriedAt;
            for (const auto& tier : activeAgyAccount->LastQuota->Tiers)
            {
                const bool is5h = tier.Id.ends_with(L"-5h");
                const bool isWeekly = tier.Id.ends_with(L"-weekly");
                if (is5h && (!agy5hRem.has_value() || tier.RemainingFraction < *agy5hRem))
                {
                    agy5hRem = std::clamp(tier.RemainingFraction, 0.0, 1.0);
                    agy5hReset = ::TerminalApp::AgyAccounts::FormatQuotaResetCountdown(tier.ResetTime, snap.GeneratedAtMs).value_or(L"");
                }
                else if (isWeekly && (!agyWeeklyRem.has_value() || tier.RemainingFraction < *agyWeeklyRem))
                {
                    agyWeeklyRem = std::clamp(tier.RemainingFraction, 0.0, 1.0);
                    agyWeeklyReset = ::TerminalApp::AgyAccounts::FormatQuotaResetCountdown(tier.ResetTime, snap.GeneratedAtMs).value_or(L"");
                }
            }
        }

        const bool hasLiveAgyQuota = agy5hRem.has_value() || agyWeeklyRem.has_value();
        const bool agyLowQuota = (agy5hRem.has_value() && *agy5hRem <= ::TerminalApp::AgyAccounts::LowQuotaWarningThreshold) ||
                                 (agyWeeklyRem.has_value() && *agyWeeklyRem <= ::TerminalApp::AgyAccounts::LowQuotaWarningThreshold);

        if (agyLowQuota)
        {
            UsageAgyBadgeBorder().Background(warnBadgeBg);
            UsageAgyBadgeBorder().BorderBrush(warnBadgeBorder);
            UsageAgyBadgeText().Foreground(warnBadgeFg);
            UsageAgyBadgeText().Text(RS_(L"UsageOverlay_BadgeLowQuota"));
        }
        else
        {
            UsageAgyBadgeBorder().Background(SolidColorBrush{ ColorHelper::FromArgb(0x26, 0x7A, 0xA2, 0xF7) });
            UsageAgyBadgeBorder().BorderBrush(SolidColorBrush{ ColorHelper::FromArgb(0x4D, 0x7A, 0xA2, 0xF7) });
            UsageAgyBadgeText().Foreground(SolidColorBrush{ ColorHelper::FromArgb(0xFF, 0x93, 0xB4, 0xFA) });
            UsageAgyBadgeText().Text(hasLiveAgyQuota ? RS_(L"UsageOverlay_BadgeLiveQuota") : RS_(L"UsageOverlay_BadgeLocal"));
        }

        const auto agyAgeTs = agyQuotaTs > 0 ? agyQuotaTs : snap.Agy.UpdatedAtMs;
        UsageAgyUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(agyAgeTs, snap.GeneratedAtMs));

        UsageAgyAccountRow().Visibility(activeAgyAccount ? Visibility::Visible : Visibility::Collapsed);
        if (activeAgyAccount)
        {
            const auto compactLabel = ::TerminalApp::AgyAccounts::FormatCompactAccountLabel(activeAgyAccount->Label, 22);
            UsageAgyAccountText().Text(compactLabel.empty() ? activeAgyAccount->Label : compactLabel);
            UsageAgySwitchButton().Content(box_value(RS_(L"UsageOverlay_AgySwitchAccount")));
        }

        UsageAgy5hRow().Visibility(agy5hRem.has_value() ? Visibility::Visible : Visibility::Collapsed);
        if (agy5hRem.has_value())
        {
            const double pct = *agy5hRem * 100.0;
            UsageAgy5hLabel().Text(RS_(L"UsageOverlay_AgyRemaining5h"));
            setBarPct(UsageAgy5hFillCol(), UsageAgy5hRestCol(), pct);
            UsageAgy5hFillBar().Background(*agy5hRem <= ::TerminalApp::AgyAccounts::LowQuotaWarningThreshold ?
                                               static_cast<Brush>(warnBarBrush) :
                                               static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0x60, 0xA5, 0xFA), ColorHelper::FromArgb(0xFF, 0x93, 0xC5, 0xFD))));
            UsageAgy5hPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(pct))));
            UsageAgy5hResetText().Text(agy5hReset);
        }

        UsageAgyWeeklyRow().Visibility(agyWeeklyRem.has_value() ? Visibility::Visible : Visibility::Collapsed);
        if (agyWeeklyRem.has_value())
        {
            const double pct = *agyWeeklyRem * 100.0;
            UsageAgyWeeklyLabel().Text(RS_(L"UsageOverlay_AgyRemainingWeekly"));
            setBarPct(UsageAgyWeeklyFillCol(), UsageAgyWeeklyRestCol(), pct);
            UsageAgyWeeklyFillBar().Background(*agyWeeklyRem <= ::TerminalApp::AgyAccounts::LowQuotaWarningThreshold ?
                                                   static_cast<Brush>(warnBarBrush) :
                                                   static_cast<Brush>(makeHorizontalGradient(ColorHelper::FromArgb(0xFF, 0x7A, 0xA2, 0xF7), ColorHelper::FromArgb(0xFF, 0xA5, 0xB4, 0xFC))));
            UsageAgyWeeklyPctText().Text(fmt::format(L"{}%", static_cast<int>(std::llround(pct))));
            UsageAgyWeeklyResetText().Text(agyWeeklyReset);
        }

        UsageAgyCacheRow().Visibility(hasLiveAgyQuota ? Visibility::Collapsed : Visibility::Visible);
        UsageAgyActivityRow().Visibility(hasLiveAgyQuota ? Visibility::Collapsed : Visibility::Visible);
        if (!hasLiveAgyQuota)
        {
            UsageAgyCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
            setBarPct(UsageAgyCacheFillCol(), UsageAgyCacheRestCol(), static_cast<double>(snap.Agy.CacheHitPercent));
            UsageAgyCachePctText().Text(fmt::format(L"{}%", snap.Agy.CacheHitPercent));
            UsageAgyActivityLabel().Text(RS_(L"UsageOverlay_Activity7d"));
            UsageAgyActivityText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ActivityFormat", snap.Agy.Turns7d, snap.Agy.Sessions7d) });
        }
        UsageAgyTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageAgyTokensText().Text(fmt::format(L"{} / {}",
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.Last24hTokens),
                                              WorkspaceUsageInspector::FormatTokens(snap.Agy.WeekTokens)));

        // -----------------------------------------------------------------
        // Bottom Card 4: DeepSeek Harness (DSH)
        // -----------------------------------------------------------------
        UsageDshBadgeText().Text(RS_(L"UsageOverlay_BadgeLocal"));
        UsageDshUpdatedText().Text(WorkspaceUsageInspector::FormatRelativeAge(snap.Dsh.UpdatedAtMs, snap.GeneratedAtMs));
        UsageDshCacheLabel().Text(RS_(L"UsageOverlay_CacheHit"));
        setBarPct(UsageDshCacheFillCol(), UsageDshCacheRestCol(), static_cast<double>(snap.Dsh.CacheHitPercent));
        UsageDshCachePctText().Text(fmt::format(L"{}%", snap.Dsh.CacheHitPercent));
        UsageDshActivityLabel().Text(RS_(L"UsageOverlay_Activity7d"));
        UsageDshActivityText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_ActivityFormat", snap.Dsh.Turns7d, snap.Dsh.Sessions7d) });
        UsageDshCostLabel().Text(RS_(L"UsageOverlay_EstWeeklyCost"));
        UsageDshCostText().Text(WorkspaceUsageInspector::FormatUsd(snap.Dsh.EstimatedCostWeekUsd));
        UsageDshTokensLabel().Text(RS_(L"UsageOverlay_Tokens24h7d"));
        UsageDshTokensText().Text(fmt::format(L"{} / {}",
                                              WorkspaceUsageInspector::FormatTokens(snap.Dsh.Last24hTokens),
                                              WorkspaceUsageInspector::FormatTokens(snap.Dsh.WeekTokens)));

        // Footer Strip
        const uint32_t totalScannedFiles = snap.CacheHitFiles + snap.ParsedFiles;
        if (totalScannedFiles > 0)
        {
            const uint32_t cacheHitRate = static_cast<uint32_t>((static_cast<uint64_t>(snap.CacheHitFiles) * 100ull + totalScannedFiles / 2ull) / totalScannedFiles);
            UsageFooterSourceText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_FooterIndexStats", cacheHitRate, snap.ScanDurationMs) });
        }
        else
        {
            UsageFooterSourceText().Text(RS_(L"UsageOverlay_FooterSource"));
        }

        const auto footerBreakdownAll = snap.BreakdownFor(_usageRange, L"all");
        UsageFooterTotalText().Text(winrt::hstring{ RS_fmt(L"UsageOverlay_FooterTotalWindow",
                                                           _usageRange,
                                                           WorkspaceUsageInspector::FormatUsd(footerBreakdownAll.EstimatedCostUsd),
                                                           footerBreakdownAll.CacheHitPercent()) });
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
        _RefreshUsageOverlayAsync(true, true);
    }

    void TerminalPage::_UsageClose_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _SetUsageOverlayOpen(false);
    }

    void TerminalPage::_UsageRange1d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange = L"24h";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageRange7d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange = L"7d";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageRange30d_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageRange = L"30d";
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

    void TerminalPage::_UsageFilterDsh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _usageProviderFilter = L"dsh";
        _RenderUsageOverlay();
    }

    void TerminalPage::_UsageAgySwitchAccount_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _SetUsageOverlayOpen(false);
        OpenAgyAccountsUI();
    }
}
