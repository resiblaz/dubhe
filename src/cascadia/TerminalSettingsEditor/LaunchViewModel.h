// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include "LaunchViewModel.g.h"
#include "ViewModelHelpers.h"
#include "Utils.h"
#include <cppwinrt_utils.h>

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct LaunchViewModel : LaunchViewModelT<LaunchViewModel>, ViewModelHelper<LaunchViewModel>
    {
    public:
        LaunchViewModel(Model::CascadiaSettings settings);

        // LanguageDisplayConverter maps the given BCP 47 tag to a localized string.
        // For instance "en-US" produces "English (United States)", while "de-DE" produces
        // "Deutsch (Deutschland)". This works independently of the user's locale.
        static winrt::hstring LanguageDisplayConverter(const winrt::hstring& tag);

        winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> LanguageList();
        winrt::Windows::Foundation::IInspectable CurrentLanguage();
        void CurrentLanguage(const winrt::Windows::Foundation::IInspectable& tag);

        winrt::hstring LaunchSizeCurrentValue() const;
        winrt::hstring LaunchParametersCurrentValue();
        double InitialPosX();
        double InitialPosY();
        void InitialPosX(double xCoord);
        void InitialPosY(double yCoord);
        void UseDefaultLaunchPosition(bool useDefaultPosition);
        bool UseDefaultLaunchPosition();

        IInspectable CurrentDefaultProfile();
        void CurrentDefaultProfile(const IInspectable& value);
        winrt::Windows::Foundation::Collections::IObservableVector<Model::Profile> DefaultProfiles() const;

        IInspectable CurrentDefaultTerminal();
        void CurrentDefaultTerminal(const IInspectable& value);
        winrt::Windows::Foundation::Collections::IObservableVector<Model::DefaultTerminal> DefaultTerminals() const;

        // We cannot use the macro for LaunchMode because we want to insert an event into the setter
        winrt::Windows::Foundation::IInspectable CurrentLaunchMode();
        void CurrentLaunchMode(const winrt::Windows::Foundation::IInspectable& enumEntry);
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> LaunchModeList();

        winrt::Windows::Foundation::IInspectable CurrentProxyMode();
        void CurrentProxyMode(const winrt::Windows::Foundation::IInspectable& enumEntry);
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> ProxyModeList();

        winrt::Windows::Foundation::IInspectable CurrentProxyScope();
        void CurrentProxyScope(const winrt::Windows::Foundation::IInspectable& enumEntry);
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> ProxyScopeList();

        bool ProxyAgentAgy() const;
        void ProxyAgentAgy(bool enabled);
        bool ProxyAgentCodex() const;
        void ProxyAgentCodex(bool enabled);
        bool ProxyAgentClaude() const;
        void ProxyAgentClaude(bool enabled);
        bool ProxyAgentDsh() const;
        void ProxyAgentDsh(bool enabled);

        winrt::hstring ProxyCurrentValue();
        bool IsProxyEnabled() const;
        bool IsManualProxy() const;
        bool IsSystemProxy() const;
        bool IsAgentScope() const;
        winrt::hstring SystemProxyStatusText() const;
        winrt::hstring ProxyValidationMessage() const;
        bool HasProxyValidationMessage() const;
        void ReadSystemProxy();

        GETSET_BINDABLE_ENUM_SETTING(DefaultInputScope, winrt::Microsoft::Terminal::Control::DefaultInputScope, _Settings.WindowSettingsDefaults().DefaultInputScope);
        GETSET_BINDABLE_ENUM_SETTING(FirstWindowPreference, Model::FirstWindowPreference, _Settings.GlobalSettings().FirstWindowPreference);
        GETSET_BINDABLE_ENUM_SETTING(WindowingBehavior, Model::WindowingMode, _Settings.GlobalSettings().WindowingBehavior);

        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.GlobalSettings(), AutoResumeAgentSessions);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.GlobalSettings(), ProxyUrl);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.GlobalSettings(), ProxyNoProxy);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.WindowSettingsDefaults(), CenterOnLaunch);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.WindowSettingsDefaults(), InitialRows);
        PERMANENT_OBSERVABLE_PROJECTED_SETTING(_Settings.WindowSettingsDefaults(), InitialCols);

        bool StartOnUserLoginAvailable();
        safe_void_coroutine PrepareStartOnUserLoginSettings();
        bool StartOnUserLoginConfigurable();
        winrt::hstring StartOnUserLoginStatefulHelpText();
        bool StartOnUserLogin();
        safe_void_coroutine StartOnUserLogin(bool enable);

    private:
        Model::CascadiaSettings _Settings;
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> _languageList;
        winrt::Windows::Foundation::IInspectable _currentLanguage;
        bool _useDefaultLaunchPosition;

        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _LaunchModeList;
        winrt::Windows::Foundation::Collections::IMap<Model::LaunchMode, winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _LaunchModeMap;

        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _ProxyModeList;
        winrt::Windows::Foundation::Collections::IMap<Model::ProxyMode, winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _ProxyModeMap;
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _ProxyScopeList;
        winrt::Windows::Foundation::Collections::IMap<Model::ProxyScope, winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> _ProxyScopeMap;
        winrt::hstring _proxyReadNotice;

        bool _isProxyAgentEnabled(std::wstring_view provider) const;
        void _setProxyAgentEnabled(std::wstring_view provider, bool enabled);
        void _notifyProxyUiChanged();

        winrt::Windows::ApplicationModel::StartupTask _startOnUserLoginTask{ nullptr };
    };
};

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(LaunchViewModel);
}
