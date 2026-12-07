// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"

#include <robuffer.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;

namespace winrt::TerminalApp::implementation
{
    void WorkspaceSidebar::_RemoteBridgeFlyout_Opening(const IInspectable&, const IInspectable&)
    {
        if (_layoutElementsReady)
        {
            RemoteBridgeCopyFeedbackText().Visibility(Visibility::Collapsed);
            _ApplyRemoteBridgeStatus(_remoteBridgeStatus, _remoteBridgeBusy);
        }
        _RefreshRemoteBridgeAsync(false);
    }

    void WorkspaceSidebar::_SidebarFooterRemote_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_layoutElementsReady)
        {
            return;
        }
        RemoteBridgeFlyout().ShowAt(SidebarFooterRemoteButton());
    }

    void WorkspaceSidebar::_RemoteBridgeToggle_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteBridgeAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeRefresh_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _RefreshRemoteBridgeAsync(true);
    }

    void WorkspaceSidebar::_RemoteBridgeCopyUri_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (_remoteBridgeStatus.PairUri.empty())
        {
            return;
        }
        DataPackage dataPackage{};
        dataPackage.SetText(_remoteBridgeStatus.PairUri);
        Clipboard::SetContent(dataPackage);
        Clipboard::Flush();

        if (_layoutElementsReady)
        {
            RemoteBridgeCopyFeedbackText().Text(RS_(L"WorkspaceSidebar_RemoteCopied"));
            RemoteBridgeCopyFeedbackText().Visibility(Visibility::Visible);
        }
    }

    void WorkspaceSidebar::_RemoteBridgeAutoStart_Click(const IInspectable&, const RoutedEventArgs&)
    {
        if (!_layoutElementsReady)
        {
            return;
        }
        const auto checked = RemoteBridgeAutoStartCheckBox().IsChecked();
        const bool enabled = checked && checked.Value();
        WorkspaceRemoteBridge::SaveAutoStartPreference(enabled);
        if (enabled && !_remoteBridgeStatus.Running && !_remoteBridgeBusy)
        {
            _ToggleRemoteBridgeAsync();
        }
    }

    void WorkspaceSidebar::_RemoteBridgeHooks_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteHooksAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeTunnel_Click(const IInspectable&, const RoutedEventArgs&)
    {
        _ToggleRemoteTunnelAsync();
    }

    void WorkspaceSidebar::_RemoteBridgeRevokeDevice_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto btn = sender.try_as<FrameworkElement>())
        {
            if (const auto id = btn.Tag().try_as<winrt::hstring>(); id && !id->empty())
            {
                _RevokeRemoteDeviceAsync(std::wstring{ *id });
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_AutoStartRemoteBridgeAsync()
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                std::wstring startError;
                if (self->_remoteBridge.Start(startError, WorkspaceRemoteBridge::DefaultPort))
                {
                    for (int attempt = 0; attempt < 20; ++attempt)
                    {
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                        if (nextStatus.Running)
                        {
                            break;
                        }
                        Sleep(150);
                    }
                }
                else if (!startError.empty())
                {
                    nextStatus.ErrorMessage = std::move(startError);
                }
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteHooksAsync()
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const bool shouldInstall = !(_remoteBridgeStatus.ClaudeHookInstalled && _remoteBridgeStatus.CodexHookInstalled);
        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.InstallHooks(shouldInstall, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteTunnelAsync()
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const bool shouldEnable = !_remoteBridgeStatus.TunnelRunning;
        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.ToggleTunnel(shouldEnable, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_RevokeRemoteDeviceAsync(std::wstring deviceId)
    {
        if (_remoteBridgeBusy || !_remoteBridgeStatus.Running || deviceId.empty())
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.RevokeDevice(deviceId, WorkspaceRemoteBridge::DefaultPort);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_RefreshRemoteBridgeAsync(const bool refreshCode)
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }
        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, refreshCode);
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation && !self->_remoteBridgeBusy)
            {
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, self->_remoteBridgeBusy);
            }
        }
    }

    winrt::fire_and_forget WorkspaceSidebar::_ToggleRemoteBridgeAsync()
    {
        if (_remoteBridgeBusy)
        {
            co_return;
        }

        const auto weakThis = get_weak();
        const auto dispatcher = Dispatcher();
        if (!dispatcher)
        {
            co_return;
        }

        const auto generation = ++_remoteBridgeGeneration;
        _remoteBridgeBusy = true;
        _ApplyRemoteBridgeStatus(_remoteBridgeStatus, true);

        const bool shouldStop = _remoteBridgeStatus.Running;
        co_await winrt::resume_background();

        RemoteBridgeStatus nextStatus{};
        try
        {
            if (const auto self = weakThis.get())
            {
                if (shouldStop)
                {
                    if (self->_remoteBridge.IsOwnedRunning())
                    {
                        self->_remoteBridge.Stop();
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                    }
                    else
                    {
                        nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                        if (nextStatus.Running)
                        {
                            nextStatus.ErrorMessage = std::wstring{ RS_(L"WorkspaceSidebar_RemoteExternalStopHint") };
                        }
                    }
                }
                else
                {
                    std::wstring startError;
                    if (!self->_remoteBridge.Start(startError, WorkspaceRemoteBridge::DefaultPort))
                    {
                        nextStatus.ErrorMessage = std::move(startError);
                    }
                    else
                    {
                        // Poll briefly until the newly spawned Node.js sidecar opens its HTTPS listener.
                        for (int attempt = 0; attempt < 20; ++attempt)
                        {
                            nextStatus = self->_remoteBridge.RefreshStatus(WorkspaceRemoteBridge::DefaultPort, false);
                            if (nextStatus.Running)
                            {
                                break;
                            }
                            Sleep(150);
                        }
                        if (!nextStatus.Running && nextStatus.ErrorMessage.empty())
                        {
                            nextStatus.ErrorMessage = L"Remote Bridge started but did not respond on 127.0.0.1:47710.";
                        }
                    }
                }
            }
        }
        CATCH_LOG();

        co_await wil::resume_foreground(dispatcher);
        if (const auto self = weakThis.get())
        {
            if (self->_remoteBridgeGeneration == generation)
            {
                self->_remoteBridgeBusy = false;
                self->_remoteBridgeStatus = std::move(nextStatus);
                self->_ApplyRemoteBridgeStatus(self->_remoteBridgeStatus, false);
            }
        }
    }

    void WorkspaceSidebar::_ApplyRemoteBridgeStatus(const RemoteBridgeStatus& status, const bool busy)
    {
        if (!_layoutElementsReady)
        {
            return;
        }

        RemoteBridgeRunningDot().Visibility(status.Running ? Visibility::Visible : Visibility::Collapsed);
        SidebarFooterRemoteDot().Opacity(status.Running ? 1.0 : 0.35);
        if (const auto bg = status.Running ?
                                Resources().TryLookup(box_value(L"WorkspaceFooterRemoteBgBrush")).try_as<Brush>() :
                                Brush{ SolidColorBrush{ Windows::UI::Colors::Transparent() } })
        {
            SidebarFooterRemotePill().Background(bg);
        }
        if (const auto fg = status.Running ?
                                Resources().TryLookup(box_value(L"WorkspaceFooterRemoteFgBrush")).try_as<Brush>() :
                                Application::Current().Resources().TryLookup(box_value(L"WorkspaceChromeTextTertiaryBrush")).try_as<Brush>())
        {
            SidebarFooterRemoteText().Foreground(fg);
        }
        if (status.Running)
        {
            SidebarFooterRemoteText().Text(
                status.PairedDeviceCount > 0 ?
                    winrt::hstring{ L"Remote \u00B7 " + std::to_wstring(status.PairedDeviceCount) } :
                    winrt::hstring{ L"Remote" });
        }
        else
        {
            SidebarFooterRemoteText().Text(L"Remote Off");
        }
        SidebarFooterTunnelBadge().Visibility(
            status.Running && status.TunnelRunning && !status.TunnelPublicUrl.empty() ?
                Visibility::Visible :
                Visibility::Collapsed);
        RemoteBridgeToggleButton().IsEnabled(!busy);
        RemoteBridgeRefreshButton().IsEnabled(!busy && status.Running);

        if (busy)
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteStarting"));
            RemoteBridgeToggleButton().Content(box_value(status.Running ? RS_(L"WorkspaceSidebar_RemoteStop") : RS_(L"WorkspaceSidebar_RemoteStart")));
        }
        else if (status.Running)
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteRunning"));
            RemoteBridgeToggleButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteStop")));
        }
        else
        {
            RemoteBridgeStatusText().Text(RS_(L"WorkspaceSidebar_RemoteStopped"));
            RemoteBridgeToggleButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteStart")));
        }

        RemoteBridgeRunningPanel().Visibility(status.Running ? Visibility::Visible : Visibility::Collapsed);
        RemoteBridgeStoppedPanel().Visibility(status.Running ? Visibility::Collapsed : Visibility::Visible);

        if (status.Running)
        {
            RemoteBridgeCodeText().Text(status.PairingCode);
            RemoteBridgeLanUrlText().Text(status.LanUrl);
            RemoteBridgeRemoteUrlText().Text(status.RemoteUrl.empty() ? RS_(L"WorkspaceSidebar_RemoteNoIpv6") : winrt::hstring{ status.RemoteUrl });

            // Render crisp QR code bitmap when matrix changes.
            if (status.QrSize >= 21 && status.QrModules.size() == static_cast<size_t>(status.QrSize) * status.QrSize)
            {
                if (_renderedQrKey != status.QrModules)
                {
                    constexpr uint32_t quiet = 2;
                    const uint32_t totalModules = status.QrSize + quiet * 2;
                    const uint32_t scale = std::max<uint32_t>(3u, 168u / totalModules);
                    const uint32_t dim = totalModules * scale;

                    Windows::UI::Xaml::Media::Imaging::WriteableBitmap bitmap{ gsl::narrow_cast<int32_t>(dim), gsl::narrow_cast<int32_t>(dim) };
                    auto pixelBuffer = bitmap.PixelBuffer();
                    if (const auto byteAccess = pixelBuffer.try_as<::Windows::Storage::Streams::IBufferByteAccess>())
                    {
                        uint8_t* bytes = nullptr;
                        if (SUCCEEDED(byteAccess->Buffer(&bytes)) && bytes != nullptr)
                        {
                            // Fill white background (BGRA = FF FF FF FF).
                            std::memset(bytes, 0xFF, static_cast<size_t>(dim) * dim * 4);
                            for (uint32_t r = 0; r < status.QrSize; ++r)
                            {
                                for (uint32_t c = 0; c < status.QrSize; ++c)
                                {
                                    if (status.QrModules[static_cast<size_t>(r) * status.QrSize + c] != '1')
                                    {
                                        continue;
                                    }
                                    const uint32_t y0 = (r + quiet) * scale;
                                    const uint32_t x0 = (c + quiet) * scale;
                                    for (uint32_t dy = 0; dy < scale; ++dy)
                                    {
                                        uint8_t* rowPtr = bytes + (static_cast<size_t>(y0 + dy) * dim + x0) * 4;
                                        for (uint32_t dx = 0; dx < scale; ++dx)
                                        {
                                            rowPtr[dx * 4 + 0] = 0x00;
                                            rowPtr[dx * 4 + 1] = 0x00;
                                            rowPtr[dx * 4 + 2] = 0x00;
                                            rowPtr[dx * 4 + 3] = 0xFF;
                                        }
                                    }
                                }
                            }
                            bitmap.Invalidate();
                            RemoteBridgeQrImage().Source(bitmap);
                            _renderedQrKey = status.QrModules;
                        }
                    }
                }
            }

            if (!status.CertFingerprint.empty())
            {
                const auto preview = status.CertFingerprint.size() > 24 ?
                                         status.CertFingerprint.substr(0, 24) + L"…" :
                                         status.CertFingerprint;
                RemoteBridgeTlsFingerprintText().Text(preview);
                ToolTipService::SetToolTip(RemoteBridgeTlsFingerprintText(), box_value(status.CertFingerprint));
                RemoteBridgeTlsFingerprintText().Visibility(Visibility::Visible);
            }
            else
            {
                RemoteBridgeTlsFingerprintText().Text(L"HTTP (TLS disabled)");
                ToolTipService::SetToolTip(RemoteBridgeTlsFingerprintText(), nullptr);
                RemoteBridgeTlsFingerprintText().Visibility(Visibility::Visible);
            }

            // Hooks status & one-click button
            const bool allHooks = status.ClaudeHookInstalled && status.CodexHookInstalled;
            RemoteBridgeHooksStatusText().Text(
                allHooks ? RS_(L"WorkspaceSidebar_RemoteHooksStatusReady") :
                           winrt::hstring{ RS_fmt(L"WorkspaceSidebar_RemoteHooksStatusPartial",
                                                  status.ClaudeHookInstalled ? L"✓" : L"–",
                                                  status.CodexHookInstalled ? L"✓" : L"–") });
            RemoteBridgeHooksButton().Content(box_value(allHooks ? RS_(L"WorkspaceSidebar_RemoteHooksUninstall") : RS_(L"WorkspaceSidebar_RemoteHooksInstall")));
            RemoteBridgeHooksButton().IsEnabled(!busy);

            // Public Quick Tunnel status & toggle
            if (status.TunnelRunning && !status.TunnelPublicUrl.empty())
            {
                RemoteBridgeTunnelStatusText().Text(status.TunnelPublicUrl);
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStop")));
                RemoteBridgeTunnelButton().IsEnabled(!busy);
            }
            else if (status.TunnelAvailable)
            {
                RemoteBridgeTunnelStatusText().Text(RS_(L"WorkspaceSidebar_RemoteTunnelReady"));
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStart")));
                RemoteBridgeTunnelButton().IsEnabled(!busy);
            }
            else
            {
                RemoteBridgeTunnelStatusText().Text(RS_(L"WorkspaceSidebar_RemoteTunnelMissing"));
                RemoteBridgeTunnelButton().Content(box_value(RS_(L"WorkspaceSidebar_RemoteTunnelStart")));
                RemoteBridgeTunnelButton().IsEnabled(false);
            }

            // Paired devices list with Revoke buttons
            const auto devicesList = RemoteBridgeDevicesList();
            devicesList.Children().Clear();
            if (!status.Devices.empty())
            {
                RemoteBridgeDevicesSection().Visibility(Visibility::Visible);
                for (const auto& dev : status.Devices)
                {
                    Grid row{};
                    ColumnDefinition col0{};
                    col0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                    ColumnDefinition col1{};
                    col1.Width(GridLengthHelper::Auto());
                    row.ColumnDefinitions().Append(col0);
                    row.ColumnDefinitions().Append(col1);

                    TextBlock nameText{};
                    nameText.Text(dev.Name);
                    nameText.FontSize(11.5);
                    nameText.VerticalAlignment(VerticalAlignment::Center);
                    nameText.TextTrimming(TextTrimming::CharacterEllipsis);
                    Grid::SetColumn(nameText, 0);

                    Button revokeBtn{};
                    revokeBtn.Content(box_value(RS_(L"WorkspaceSidebar_RemoteDeviceRevoke")));
                    revokeBtn.FontSize(10.5);
                    revokeBtn.Height(24);
                    revokeBtn.Padding(Thickness{ 8, 0, 8, 0 });
                    revokeBtn.IsEnabled(!busy);
                    revokeBtn.Tag(box_value(winrt::hstring{ dev.Id }));
                    revokeBtn.Click({ get_weak(), &WorkspaceSidebar::_RemoteBridgeRevokeDevice_Click });
                    Grid::SetColumn(revokeBtn, 1);

                    row.Children().Append(nameText);
                    row.Children().Append(revokeBtn);
                    devicesList.Children().Append(row);
                }
            }
            else
            {
                RemoteBridgeDevicesSection().Visibility(Visibility::Collapsed);
            }

            RemoteBridgePairedCountText().Text(RS_fmt(L"WorkspaceSidebar_RemotePairedDevices", status.PairedDeviceCount));
            RemoteBridgeCopyUriButton().IsEnabled(!status.PairUri.empty());
        }

        if (!status.ErrorMessage.empty())
        {
            RemoteBridgeErrorText().Text(status.ErrorMessage);
            RemoteBridgeErrorText().Visibility(Visibility::Visible);
        }
        else
        {
            RemoteBridgeErrorText().Text(L"");
            RemoteBridgeErrorText().Visibility(Visibility::Collapsed);
        }
    }
}
