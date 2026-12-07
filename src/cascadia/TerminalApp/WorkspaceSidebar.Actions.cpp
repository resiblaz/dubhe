// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "WorkspaceSidebar.h"

#include <shellapi.h>

using namespace winrt;
using namespace winrt::Windows::ApplicationModel::DataTransfer;
using namespace winrt::Windows::UI::Xaml;

namespace winrt::TerminalApp::implementation
{
    void WorkspaceSidebar::_Chevron_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ToggleWorkspaceCollapsed(item.WorkspaceId());
        }
    }

    void WorkspaceSidebar::_AddSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            _treeModel.SetWorkspaceCollapsed(item.WorkspaceId(), false);
            NewSurfaceRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_OpenDirectory_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            const auto dir = item.WorkingDirectory();
            if (!dir.empty())
            {
                ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }
    }

    void WorkspaceSidebar::_CopyPath_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            const auto dir = item.WorkingDirectory();
            if (!dir.empty())
            {
                DataPackage dataPackage{};
                dataPackage.SetText(dir);
                Clipboard::SetContent(dataPackage);
                Clipboard::Flush();
            }
        }
    }

    void WorkspaceSidebar::_CloseSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            CloseSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_RenameSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            RenameSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_SplitSurface_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto surface = _SurfaceFromSender(sender))
        {
            SplitSurfaceRequested.raise(*this, surface);
        }
    }

    void WorkspaceSidebar::_Pin_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            PinRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_Close_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            CloseRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_CloseOthers_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            CloseOthersRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_Rename_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            RenameRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_SaveSnapshot_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            SaveSnapshotRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ConfigureAgentResume_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ConfigureAgentResumeRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ResumeAgent_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ResumeAgentRequested.raise(*this, item);
        }
    }

    void WorkspaceSidebar::_ClearAgentResume_Click(const IInspectable& sender, const RoutedEventArgs&)
    {
        if (const auto item = _ItemFromSender(sender))
        {
            ClearAgentResumeRequested.raise(*this, item);
        }
    }
}
