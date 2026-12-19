// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "LaunchViewModel.h"
#include "LaunchViewModel.g.cpp"
#include "EnumEntry.h"

#include <WtExeUtils.h>
#include <unordered_set>

using namespace winrt::Windows::UI::Xaml::Navigation;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::Terminal::Settings::Model;
using namespace winrt::Windows::UI::Xaml::Data;

static constexpr std::wstring_view StartupTaskName = L"StartTerminalOnLoginTask";

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    // For ComboBox an empty SelectedItem string denotes no selection.
    // What we want instead is for "Use system language" to be selected by default.
    // --> "und" is synonymous for "Use system language".
    constexpr std::wstring_view systemLanguageTag{ L"und" };

    static constexpr std::array appLanguageTags{
        L"en-US",
        L"de-DE",
        L"es-ES",
        L"fr-FR",
        L"it-IT",
        L"ja",
        L"ko",
        L"pt-BR",
        L"qps-PLOC",
        L"qps-PLOCA",
        L"qps-PLOCM",
        L"ru",
        L"sr-Cyrl-RS",
        L"uk-UA",
        L"zh-Hans",
        L"zh-Hant",
    };

    LaunchViewModel::LaunchViewModel(Model::CascadiaSettings settings) :
        _Settings{ settings }
    {
        _useDefaultLaunchPosition = isnan(InitialPosX()) && isnan(InitialPosY());

        INITIALIZE_BINDABLE_ENUM_SETTING(DefaultInputScope, DefaultInputScope, winrt::Microsoft::Terminal::Control::DefaultInputScope, L"Globals_DefaultInputScope", L"Content");
        INITIALIZE_BINDABLE_ENUM_SETTING(FirstWindowPreference, FirstWindowPreference, FirstWindowPreference, L"Globals_FirstWindowPreference", L"Content");
        INITIALIZE_BINDABLE_ENUM_SETTING(LaunchMode, LaunchMode, LaunchMode, L"Globals_LaunchMode", L"Content");
        // More options were added to the JSON mapper when the enum was made into [Flags]
        // but we want to preserve the previous set of options in the UI.
        _LaunchModeList.RemoveAt(7); // maximizedFullscreenFocus
        _LaunchModeList.RemoveAt(6); // fullscreenFocus
        _LaunchModeList.RemoveAt(3); // maximizedFullscreen
        INITIALIZE_BINDABLE_ENUM_SETTING(WindowingBehavior, WindowingMode, WindowingMode, L"Globals_WindowingBehavior", L"Content");
        INITIALIZE_BINDABLE_ENUM_SETTING(ProxyMode, ProxyMode, ProxyMode, L"Globals_ProxyMode", L"Content");
        INITIALIZE_BINDABLE_ENUM_SETTING(ProxyScope, ProxyScope, ProxyScope, L"Globals_ProxyScope", L"Content");

        // Add a property changed handler to our own property changed event.
        // This propagates changes from the settings model to anybody listening to our
        // unique view model members.
        PropertyChanged([this](auto&&, const PropertyChangedEventArgs& args) {
            const auto viewModelProperty{ args.PropertyName() };
            if (viewModelProperty == L"CenterOnLaunch")
            {
                _NotifyChanges(L"LaunchParametersCurrentValue");
            }
            else if (viewModelProperty == L"InitialCols" || viewModelProperty == L"InitialRows")
            {
                _NotifyChanges(L"LaunchSizeCurrentValue");
            }
            else if (viewModelProperty == L"ProxyUrl")
            {
                _proxyReadNotice = {};
                _NotifyChanges(L"ProxyCurrentValue", L"ProxyValidationMessage", L"HasProxyValidationMessage");
            }
            else if (viewModelProperty == L"ProxyNoProxy")
            {
                _NotifyChanges(L"ProxyCurrentValue");
            }
        });
    }

    winrt::hstring LaunchViewModel::LanguageDisplayConverter(const winrt::hstring& tag)
    {
        if (tag == systemLanguageTag)
        {
            return RS_(L"Globals_LanguageDefault");
        }

        winrt::Windows::Globalization::Language language{ tag };
        return language.NativeName();
    }

    // Returns the list of languages the user may override the application language with.
    // The returned list are BCP 47 language tags like {"und", "en-US", "de-DE", "es-ES", ...}.
    // "und" is short for "undefined" and is synonymous for "Use system language" in this code.
    winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> LaunchViewModel::LanguageList()
    {
        if (_languageList)
        {
            return _languageList;
        }

        // In order to return the language list this code does the following:
        // [1] Get all possible languages we want to allow the user to choose.
        //     We have to acquire languages from multiple sources, creating duplicates. See below at [1].
        // [2] Sort languages by their ASCII tags, forcing the UI in a consistent/stable order.
        //     I wanted to sort the localized language names initially, but it turned out to be complex.
        // [3] Remove potential duplicates in our language list from [1].
        //     We don't want to have en-US twice in the list, do we?
        // [4] Optionally remove unwanted language tags (like pseudo-localizations).

        std::vector<winrt::hstring> tags;

        // [1]:
        {
            // ManifestLanguages contains languages the app ships with.
            // Unfortunately, we cannot use this source. Our manifest must contain the
            // ~100 languages that are localized for the shell extension and start menu
            // presentation so we align with Windows display languages for those surfaces.
            // However, the actual content of our application is limited to a much smaller
            // subset of approximately 14 languages. As such, we will code the limited
            // subset of languages that we support for selection within the Settings
            // dropdown to steer users towards the ones that we can display in the app.

            // As per the function definition, the first item
            // is always "Use system language" ("und").
            tags.emplace_back(systemLanguageTag);

            // Add our hard-coded languages after the system definition.
            for (const auto& v : appLanguageTags)
            {
                tags.push_back(v);
            }
        }

        // NOTE: The size of tags is always >0, due to tags[0] being hard-coded to "und".
        const auto tagsBegin = ++tags.begin();
        const auto tagsEnd = tags.end();

        // [2]:
        std::sort(tagsBegin, tagsEnd);

        // I'd love for both, std::unique and std::remove_if, to occur in a single loop,
        // but the code turned out to be complex and even less maintainable, so I gave up.
        {
            // [3] part 1:
            auto it = std::unique(tagsBegin, tagsEnd);

            // The qps- languages are useful for testing ("pseudo-localization").
            // --> Leave them in if debug features are enabled.
            if (!_Settings.GlobalSettings().DebugFeaturesEnabled())
            {
                // [4] part 1:
                it = std::remove_if(tagsBegin, it, [](const winrt::hstring& tag) -> bool {
                    return til::starts_with(tag, L"qps-");
                });
            }

            // [3], [4] part 2 (completing the so called "erase-remove idiom"):
            tags.erase(it, tagsEnd);
        }

        _languageList = winrt::single_threaded_observable_vector(std::move(tags));
        return _languageList;
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentLanguage()
    {
        if (_currentLanguage)
        {
            return _currentLanguage;
        }

        winrt::hstring currentLanguage;
        if (IsPackaged())
        {
            // NOTE: PrimaryLanguageOverride throws if this instance is unpackaged.
            currentLanguage = winrt::Windows::Globalization::ApplicationLanguages::PrimaryLanguageOverride();
        }
        else
        {
            if (_Settings.GlobalSettings().HasLanguage())
            {
                currentLanguage = _Settings.GlobalSettings().Language();
            }
        }

        if (currentLanguage.empty())
        {
            currentLanguage = systemLanguageTag;
        }
        _currentLanguage = winrt::box_value(currentLanguage);
        return _currentLanguage;
    }

    void LaunchViewModel::CurrentLanguage(const winrt::Windows::Foundation::IInspectable& tag)
    {
        _currentLanguage = tag;

        const auto currentLanguage = winrt::unbox_value<winrt::hstring>(_currentLanguage);
        if (currentLanguage == systemLanguageTag)
        {
            _Settings.GlobalSettings().ClearLanguage();
        }
        else
        {
            _Settings.GlobalSettings().Language(currentLanguage);
        }
    }

    winrt::hstring LaunchViewModel::LaunchSizeCurrentValue() const
    {
        return til::hstring_format(FMT_COMPILE(L"{} × {}"), InitialCols(), InitialRows());
    }

    winrt::hstring LaunchViewModel::LaunchParametersCurrentValue()
    {
        const auto launchModeString = CurrentLaunchMode().as<EnumEntry>()->EnumName();

        winrt::hstring result;

        // Append the launch position part
        if (UseDefaultLaunchPosition())
        {
            result = fmt::format(FMT_COMPILE(L"{}, {}"), launchModeString, RS_(L"Globals_DefaultLaunchPositionCheckbox/Content"));
        }
        else
        {
            const auto xPosString = isnan(InitialPosX()) ? RS_(L"Globals_LaunchModeDefault/Content") : winrt::to_hstring(gsl::narrow_cast<int>(InitialPosX()));
            const auto yPosString = isnan(InitialPosY()) ? RS_(L"Globals_LaunchModeDefault/Content") : winrt::to_hstring(gsl::narrow_cast<int>(InitialPosY()));
            result = fmt::format(FMT_COMPILE(L"{}, ({},{})"), launchModeString, xPosString, yPosString);
        }

        // Append the CenterOnLaunch part
        result = CenterOnLaunch() ? til::hstring_format(FMT_COMPILE(L"{}, {}"), result, RS_(L"Globals_CenterOnLaunchCentered")) : result;
        return result;
    }

    double LaunchViewModel::InitialPosX()
    {
        const auto x = _Settings.WindowSettingsDefaults().InitialPosition().X;
        // If there's no value here, return NAN - XAML will ignore it and
        // put the placeholder text in the box instead
        const auto xCoord = x.try_as<int32_t>();
        return xCoord.has_value() ? gsl::narrow_cast<double>(xCoord.value()) : NAN;
    }

    double LaunchViewModel::InitialPosY()
    {
        const auto y = _Settings.WindowSettingsDefaults().InitialPosition().Y;
        // If there's no value here, return NAN - XAML will ignore it and
        // put the placeholder text in the box instead
        const auto yCoord = y.try_as<int32_t>();
        return yCoord.has_value() ? gsl::narrow_cast<double>(yCoord.value()) : NAN;
    }

    void LaunchViewModel::InitialPosX(double xCoord)
    {
        winrt::Windows::Foundation::IReference<int32_t> xCoordRef;
        // If the value was cleared, xCoord will be NAN, so check for that
        if (!isnan(xCoord))
        {
            xCoordRef = gsl::narrow_cast<int32_t>(xCoord);
        }
        const LaunchPosition newPos{ xCoordRef, _Settings.WindowSettingsDefaults().InitialPosition().Y };
        _Settings.WindowSettingsDefaults().InitialPosition(newPos);
        _NotifyChanges(L"LaunchParametersCurrentValue");
    }

    void LaunchViewModel::InitialPosY(double yCoord)
    {
        winrt::Windows::Foundation::IReference<int32_t> yCoordRef;
        // If the value was cleared, yCoord will be NAN, so check for that
        if (!isnan(yCoord))
        {
            yCoordRef = gsl::narrow_cast<int32_t>(yCoord);
        }
        const LaunchPosition newPos{ _Settings.WindowSettingsDefaults().InitialPosition().X, yCoordRef };
        _Settings.WindowSettingsDefaults().InitialPosition(newPos);
        _NotifyChanges(L"LaunchParametersCurrentValue");
    }

    void LaunchViewModel::UseDefaultLaunchPosition(bool useDefaultPosition)
    {
        _useDefaultLaunchPosition = useDefaultPosition;
        if (useDefaultPosition)
        {
            InitialPosX(NAN);
            InitialPosY(NAN);
        }
        _NotifyChanges(L"UseDefaultLaunchPosition", L"LaunchParametersCurrentValue", L"InitialPosX", L"InitialPosY");
    }

    bool LaunchViewModel::UseDefaultLaunchPosition()
    {
        return _useDefaultLaunchPosition;
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentLaunchMode()
    {
        return winrt::box_value<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>(_LaunchModeMap.Lookup(_Settings.WindowSettingsDefaults().LaunchMode()));
    }

    void LaunchViewModel::CurrentLaunchMode(const winrt::Windows::Foundation::IInspectable& enumEntry)
    {
        if (const auto ee = enumEntry.try_as<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>())
        {
            const auto setting = winrt::unbox_value<LaunchMode>(ee.EnumValue());
            _Settings.WindowSettingsDefaults().LaunchMode(setting);
            _NotifyChanges(L"LaunchParametersCurrentValue");
        }
    }

    winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> LaunchViewModel::LaunchModeList()
    {
        return _LaunchModeList;
    }

    namespace
    {
        struct EditorSystemProxySnapshot
        {
            bool Enabled{ false };
            std::wstring RawProxyServer;
            std::wstring RawProxyOverride;
            std::wstring NormalizedUrl;
            std::wstring NormalizedNoProxy;
        };

        std::wstring_view trimProxyWhitespace(std::wstring_view text) noexcept
        {
            while (!text.empty() && (text.front() == L' ' || text.front() == L'\t' || text.front() == L'\r' || text.front() == L'\n'))
            {
                text.remove_prefix(1);
            }
            while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n'))
            {
                text.remove_suffix(1);
            }
            return text;
        }

        std::wstring toLowerProxyAscii(const std::wstring_view text)
        {
            std::wstring lowered{ text };
            for (auto& ch : lowered)
            {
                if (ch >= L'A' && ch <= L'Z')
                {
                    ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
            }
            return lowered;
        }

        bool equalsIgnoreCaseProxyAscii(const std::wstring_view left, const std::wstring_view right) noexcept
        {
            if (left.size() != right.size())
            {
                return false;
            }
            for (size_t i = 0; i < left.size(); ++i)
            {
                auto a = left[i];
                auto b = right[i];
                if (a >= L'A' && a <= L'Z')
                {
                    a = static_cast<wchar_t>(a - L'A' + L'a');
                }
                if (b >= L'A' && b <= L'Z')
                {
                    b = static_cast<wchar_t>(b - L'A' + L'a');
                }
                if (a != b)
                {
                    return false;
                }
            }
            return true;
        }

        bool tryParseProxyPort(const std::wstring_view portText) noexcept
        {
            if (portText.empty() || portText.size() > 5)
            {
                return false;
            }
            uint32_t value = 0;
            for (const auto ch : portText)
            {
                if (ch < L'0' || ch > L'9')
                {
                    return false;
                }
                value = value * 10 + static_cast<uint32_t>(ch - L'0');
            }
            return value >= 1 && value <= 65535;
        }

        std::wstring sanitizeEditorProxyUrl(const std::wstring_view rawUrl)
        {
            const auto trimmed = trimProxyWhitespace(rawUrl);
            if (trimmed.empty() || trimmed.size() > 256)
            {
                return {};
            }
            for (const auto ch : trimmed)
            {
                if (ch <= 0x1F || ch == 0x7F)
                {
                    return {};
                }
            }
            if (trimmed.find_first_of(L" \t\r\n@\"'`%$;&|<>(){}!\\?#") != std::wstring_view::npos)
            {
                return {};
            }

            const auto schemePos = trimmed.find(L"://");
            if (schemePos == std::wstring_view::npos)
            {
                return {};
            }
            const auto scheme = toLowerProxyAscii(trimmed.substr(0, schemePos));
            if (scheme != L"http" && scheme != L"https" && scheme != L"socks5" && scheme != L"socks5h" && scheme != L"socks4")
            {
                return {};
            }

            auto authority = trimmed.substr(schemePos + 3);
            if (!authority.empty() && authority.back() == L'/')
            {
                authority.remove_suffix(1);
            }
            if (authority.empty() || authority.find(L'/') != std::wstring_view::npos)
            {
                return {};
            }

            std::wstring_view portView;
            if (authority.front() == L'[')
            {
                const auto closeBracket = authority.find(L']');
                if (closeBracket == std::wstring_view::npos || closeBracket <= 1)
                {
                    return {};
                }
                const auto hostView = authority.substr(1, closeBracket - 1);
                for (const auto ch : hostView)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'f') ||
                                    (ch >= L'A' && ch <= L'F') ||
                                    ch == L':' || ch == L'.';
                    if (!ok)
                    {
                        return {};
                    }
                }
                const auto tail = authority.substr(closeBracket + 1);
                if (!tail.empty())
                {
                    if (tail.front() != L':' || tail.size() <= 1)
                    {
                        return {};
                    }
                    portView = tail.substr(1);
                }
            }
            else
            {
                if (authority.find_first_of(L"[]") != std::wstring_view::npos)
                {
                    return {};
                }
                std::wstring_view hostView = authority;
                if (const auto colon = authority.find(L':'); colon != std::wstring_view::npos)
                {
                    if (authority.find(L':', colon + 1) != std::wstring_view::npos)
                    {
                        return {};
                    }
                    hostView = authority.substr(0, colon);
                    portView = authority.substr(colon + 1);
                    if (portView.empty())
                    {
                        return {};
                    }
                }
                if (hostView.empty() ||
                    hostView.front() == L'.' || hostView.back() == L'.' ||
                    hostView.front() == L'-' || hostView.back() == L'-' ||
                    hostView.find(L"..") != std::wstring_view::npos)
                {
                    return {};
                }
                for (const auto ch : hostView)
                {
                    const auto ok = (ch >= L'0' && ch <= L'9') ||
                                    (ch >= L'a' && ch <= L'z') ||
                                    (ch >= L'A' && ch <= L'Z') ||
                                    ch == L'.' || ch == L'-';
                    if (!ok)
                    {
                        return {};
                    }
                }
            }

            if (!portView.empty() && !tryParseProxyPort(portView))
            {
                return {};
            }

            std::wstring normalized;
            normalized.reserve(scheme.size() + 3 + authority.size());
            normalized.append(scheme);
            normalized.append(L"://");
            normalized.append(authority);
            return normalized;
        }

        std::wstring normalizeEditorWinInetProxyServer(const std::wstring_view rawProxyServer)
        {
            const auto trimmed = trimProxyWhitespace(rawProxyServer);
            if (trimmed.empty())
            {
                return {};
            }
            if (trimmed.find(L'=') != std::wstring_view::npos)
            {
                std::wstring httpsCandidate;
                std::wstring httpCandidate;
                std::wstring socksCandidate;

                size_t start = 0;
                while (start <= trimmed.size())
                {
                    const auto end = trimmed.find(L';', start);
                    const auto segment = trimProxyWhitespace(
                        end == std::wstring_view::npos ? trimmed.substr(start) : trimmed.substr(start, end - start));
                    if (const auto eq = segment.find(L'='); eq != std::wstring_view::npos)
                    {
                        const auto key = toLowerProxyAscii(trimProxyWhitespace(segment.substr(0, eq)));
                        const auto value = trimProxyWhitespace(segment.substr(eq + 1));
                        if (!value.empty())
                        {
                            if (key == L"https" && httpsCandidate.empty())
                            {
                                httpsCandidate = std::wstring{ value };
                            }
                            else if (key == L"http" && httpCandidate.empty())
                            {
                                httpCandidate = std::wstring{ value };
                            }
                            else if (key == L"socks" && socksCandidate.empty())
                            {
                                socksCandidate = std::wstring{ value };
                            }
                        }
                    }
                    if (end == std::wstring_view::npos)
                    {
                        break;
                    }
                    start = end + 1;
                }

                std::wstring selected;
                std::wstring_view defaultScheme{ L"http://" };
                if (!httpsCandidate.empty())
                {
                    selected = std::move(httpsCandidate);
                }
                else if (!httpCandidate.empty())
                {
                    selected = std::move(httpCandidate);
                }
                else if (!socksCandidate.empty())
                {
                    selected = std::move(socksCandidate);
                    defaultScheme = L"socks5://";
                }
                else
                {
                    return {};
                }

                if (selected.find(L"://") == std::wstring::npos)
                {
                    selected.insert(0, defaultScheme);
                }
                return sanitizeEditorProxyUrl(selected);
            }

            std::wstring candidate{ trimmed };
            if (candidate.find(L"://") == std::wstring::npos)
            {
                candidate.insert(0, L"http://");
            }
            return sanitizeEditorProxyUrl(candidate);
        }

        std::wstring normalizeEditorNoProxyList(const std::wstring_view rawOverride)
        {
            static constexpr std::array<std::wstring_view, 3> mandatory{ L"localhost", L"127.0.0.1", L"::1" };
            std::vector<std::wstring> tokens;
            std::unordered_set<std::wstring> seen;

            size_t start = 0;
            while (start <= rawOverride.size())
            {
                const auto end = rawOverride.find_first_of(L",;", start);
                const auto view = trimProxyWhitespace(
                    end == std::wstring_view::npos ? rawOverride.substr(start) : rawOverride.substr(start, end - start));
                if (!view.empty())
                {
                    std::wstring token = equalsIgnoreCaseProxyAscii(view, L"<local>") ? std::wstring{ L"localhost" } : std::wstring{ view };
                    const auto valid = token.size() <= 128 && std::all_of(token.begin(), token.end(), [](const wchar_t ch) noexcept {
                        return (ch >= L'0' && ch <= L'9') ||
                               (ch >= L'a' && ch <= L'z') ||
                               (ch >= L'A' && ch <= L'Z') ||
                               ch == L'.' || ch == L'_' || ch == L':' ||
                               ch == L'/' || ch == L'*' || ch == L'-';
                    });
                    if (valid && seen.insert(toLowerProxyAscii(token)).second)
                    {
                        tokens.emplace_back(std::move(token));
                    }
                }
                if (end == std::wstring_view::npos)
                {
                    break;
                }
                start = end + 1;
            }

            for (const auto m : mandatory)
            {
                if (seen.insert(std::wstring{ m }).second)
                {
                    tokens.emplace_back(m);
                }
            }

            std::wstring joined;
            for (const auto& t : tokens)
            {
                if (!joined.empty())
                {
                    joined.push_back(L',');
                }
                joined.append(t);
            }
            return joined;
        }

        std::wstring readEditorRegString(const wchar_t* subKey, const wchar_t* valueName)
        {
            DWORD byteLen = 0;
            if (RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, nullptr, &byteLen) != ERROR_SUCCESS ||
                byteLen < sizeof(wchar_t))
            {
                return {};
            }
            std::wstring buf(byteLen / sizeof(wchar_t), L'\0');
            if (RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf.data(), &byteLen) != ERROR_SUCCESS)
            {
                return {};
            }
            const auto chars = byteLen / sizeof(wchar_t);
            if (chars < buf.size())
            {
                buf.resize(chars);
            }
            while (!buf.empty() && buf.back() == L'\0')
            {
                buf.pop_back();
            }
            return buf;
        }

        EditorSystemProxySnapshot readEditorWindowsSystemProxy()
        {
            static constexpr wchar_t subKey[] = LR"(Software\Microsoft\Windows\CurrentVersion\Internet Settings)";
            EditorSystemProxySnapshot snapshot;
            DWORD enabled = 0;
            DWORD enabledSize = sizeof(enabled);
            if (RegGetValueW(HKEY_CURRENT_USER, subKey, L"ProxyEnable", RRF_RT_REG_DWORD, nullptr, &enabled, &enabledSize) == ERROR_SUCCESS)
            {
                snapshot.Enabled = (enabled != 0);
            }
            snapshot.RawProxyServer = readEditorRegString(subKey, L"ProxyServer");
            snapshot.RawProxyOverride = readEditorRegString(subKey, L"ProxyOverride");
            snapshot.NormalizedUrl = normalizeEditorWinInetProxyServer(snapshot.RawProxyServer);
            snapshot.NormalizedNoProxy = normalizeEditorNoProxyList(snapshot.RawProxyOverride);
            return snapshot;
        }
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentProxyMode()
    {
        return winrt::box_value<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>(_ProxyModeMap.Lookup(_Settings.GlobalSettings().ProxyMode()));
    }

    void LaunchViewModel::CurrentProxyMode(const winrt::Windows::Foundation::IInspectable& enumEntry)
    {
        if (const auto ee = enumEntry.try_as<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>())
        {
            const auto setting = winrt::unbox_value<ProxyMode>(ee.EnumValue());
            _Settings.GlobalSettings().ProxyMode(setting);
            _proxyReadNotice = {};
            _notifyProxyUiChanged();
        }
    }

    winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> LaunchViewModel::ProxyModeList()
    {
        return _ProxyModeList;
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentProxyScope()
    {
        return winrt::box_value<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>(_ProxyScopeMap.Lookup(_Settings.GlobalSettings().ProxyScope()));
    }

    void LaunchViewModel::CurrentProxyScope(const winrt::Windows::Foundation::IInspectable& enumEntry)
    {
        if (const auto ee = enumEntry.try_as<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry>())
        {
            const auto setting = winrt::unbox_value<ProxyScope>(ee.EnumValue());
            _Settings.GlobalSettings().ProxyScope(setting);
            _notifyProxyUiChanged();
        }
    }

    winrt::Windows::Foundation::Collections::IObservableVector<winrt::Microsoft::Terminal::Settings::Editor::EnumEntry> LaunchViewModel::ProxyScopeList()
    {
        return _ProxyScopeList;
    }

    bool LaunchViewModel::_isProxyAgentEnabled(const std::wstring_view provider) const
    {
        const auto agents = _Settings.GlobalSettings().ProxyAgents();
        if (!agents)
        {
            return true;
        }
        for (const auto& entry : agents)
        {
            if (equalsIgnoreCaseProxyAscii(trimProxyWhitespace(entry), provider))
            {
                return true;
            }
        }
        return false;
    }

    void LaunchViewModel::_setProxyAgentEnabled(const std::wstring_view provider, const bool enabled)
    {
        auto agy = _isProxyAgentEnabled(L"agy");
        auto codex = _isProxyAgentEnabled(L"codex");
        auto claude = _isProxyAgentEnabled(L"claude");
        auto dsh = _isProxyAgentEnabled(L"dsh");

        if (provider == L"agy")
        {
            agy = enabled;
        }
        else if (provider == L"codex")
        {
            codex = enabled;
        }
        else if (provider == L"claude")
        {
            claude = enabled;
        }
        else if (provider == L"dsh")
        {
            dsh = enabled;
        }

        if (agy && codex && claude && dsh)
        {
            _Settings.GlobalSettings().ClearProxyAgents();
        }
        else
        {
            std::vector<winrt::hstring> selected;
            if (agy)
            {
                selected.emplace_back(L"agy");
            }
            if (codex)
            {
                selected.emplace_back(L"codex");
            }
            if (claude)
            {
                selected.emplace_back(L"claude");
            }
            if (dsh)
            {
                selected.emplace_back(L"dsh");
            }
            _Settings.GlobalSettings().ProxyAgents(winrt::single_threaded_vector<winrt::hstring>(std::move(selected)));
        }
        _NotifyChanges(L"ProxyAgentAgy", L"ProxyAgentCodex", L"ProxyAgentClaude", L"ProxyAgentDsh", L"ProxyCurrentValue");
    }

    void LaunchViewModel::_notifyProxyUiChanged()
    {
        _NotifyChanges(
            L"CurrentProxyMode",
            L"CurrentProxyScope",
            L"ProxyCurrentValue",
            L"IsProxyEnabled",
            L"IsManualProxy",
            L"IsSystemProxy",
            L"IsAgentScope",
            L"SystemProxyStatusText",
            L"ProxyValidationMessage",
            L"HasProxyValidationMessage");
    }

    bool LaunchViewModel::ProxyAgentAgy() const
    {
        return _isProxyAgentEnabled(L"agy");
    }

    void LaunchViewModel::ProxyAgentAgy(const bool enabled)
    {
        _setProxyAgentEnabled(L"agy", enabled);
    }

    bool LaunchViewModel::ProxyAgentCodex() const
    {
        return _isProxyAgentEnabled(L"codex");
    }

    void LaunchViewModel::ProxyAgentCodex(const bool enabled)
    {
        _setProxyAgentEnabled(L"codex", enabled);
    }

    bool LaunchViewModel::ProxyAgentClaude() const
    {
        return _isProxyAgentEnabled(L"claude");
    }

    void LaunchViewModel::ProxyAgentClaude(const bool enabled)
    {
        _setProxyAgentEnabled(L"claude", enabled);
    }

    bool LaunchViewModel::ProxyAgentDsh() const
    {
        return _isProxyAgentEnabled(L"dsh");
    }

    void LaunchViewModel::ProxyAgentDsh(const bool enabled)
    {
        _setProxyAgentEnabled(L"dsh", enabled);
    }

    winrt::hstring LaunchViewModel::ProxyCurrentValue()
    {
        const auto mode = _Settings.GlobalSettings().ProxyMode();
        const auto modeName = CurrentProxyMode().as<EnumEntry>()->EnumName();
        if (mode == ProxyMode::Off)
        {
            return modeName;
        }

        const auto scopeName = CurrentProxyScope().as<EnumEntry>()->EnumName();
        if (mode == ProxyMode::Manual)
        {
            if (const auto cleanUrl = sanitizeEditorProxyUrl(_Settings.GlobalSettings().ProxyUrl()); !cleanUrl.empty())
            {
                return winrt::hstring{ fmt::format(FMT_COMPILE(L"{} · {}"), cleanUrl, scopeName) };
            }
            return winrt::hstring{ fmt::format(FMT_COMPILE(L"{} · {}"), modeName, scopeName) };
        }

        const auto sys = readEditorWindowsSystemProxy();
        if (sys.Enabled && !sys.NormalizedUrl.empty())
        {
            return winrt::hstring{ fmt::format(FMT_COMPILE(L"{} ({}) · {}"), modeName, sys.NormalizedUrl, scopeName) };
        }
        return winrt::hstring{ fmt::format(FMT_COMPILE(L"{} · {}"), modeName, scopeName) };
    }

    bool LaunchViewModel::IsProxyEnabled() const
    {
        return _Settings.GlobalSettings().ProxyMode() != ProxyMode::Off;
    }

    bool LaunchViewModel::IsManualProxy() const
    {
        return _Settings.GlobalSettings().ProxyMode() == ProxyMode::Manual;
    }

    bool LaunchViewModel::IsSystemProxy() const
    {
        return _Settings.GlobalSettings().ProxyMode() == ProxyMode::System;
    }

    bool LaunchViewModel::IsAgentScope() const
    {
        return IsProxyEnabled() && _Settings.GlobalSettings().ProxyScope() == ProxyScope::Agents;
    }

    winrt::hstring LaunchViewModel::SystemProxyStatusText() const
    {
        const auto sys = readEditorWindowsSystemProxy();
        if (sys.Enabled && !sys.NormalizedUrl.empty())
        {
            return winrt::hstring{ RS_fmt(L"Globals_ProxySystemActive", sys.NormalizedUrl) };
        }
        if (!sys.NormalizedUrl.empty())
        {
            return winrt::hstring{ RS_fmt(L"Globals_ProxySystemDisabledWithSaved", sys.NormalizedUrl) };
        }
        return RS_(L"Globals_ProxySystemNotConfigured");
    }

    winrt::hstring LaunchViewModel::ProxyValidationMessage() const
    {
        if (!IsManualProxy())
        {
            return {};
        }

        const auto rawUrl = _Settings.GlobalSettings().ProxyUrl();
        const auto trimmed = trimProxyWhitespace(rawUrl);
        if (trimmed.empty())
        {
            return !_proxyReadNotice.empty() ? _proxyReadNotice : RS_(L"Globals_ProxyUrlEmptyHint");
        }
        if (trimmed.find(L'@') != std::wstring_view::npos)
        {
            return RS_(L"Globals_ProxyUrlCredentialsUnsupported");
        }
        if (sanitizeEditorProxyUrl(trimmed).empty())
        {
            return RS_(L"Globals_ProxyUrlInvalid");
        }
        return {};
    }

    bool LaunchViewModel::HasProxyValidationMessage() const
    {
        return !ProxyValidationMessage().empty();
    }

    void LaunchViewModel::ReadSystemProxy()
    {
        const auto sys = readEditorWindowsSystemProxy();
        if (sys.NormalizedUrl.empty())
        {
            _proxyReadNotice = RS_(L"Globals_ProxyReadSystemNotFound");
            _NotifyChanges(L"ProxyValidationMessage", L"HasProxyValidationMessage");
            return;
        }

        _proxyReadNotice = {};
        ProxyUrl(winrt::hstring{ sys.NormalizedUrl });
        if (!sys.RawProxyOverride.empty())
        {
            ProxyNoProxy(winrt::hstring{ sys.NormalizedNoProxy });
        }
        else if (trimProxyWhitespace(_Settings.GlobalSettings().ProxyNoProxy()).empty())
        {
            ProxyNoProxy(L"localhost,127.0.0.1,::1");
        }
        _notifyProxyUiChanged();
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentDefaultProfile()
    {
        const auto defaultProfileGuid{ _Settings.WindowSettingsDefaults().DefaultProfile() };
        return winrt::box_value(_Settings.FindProfile(defaultProfileGuid));
    }

    void LaunchViewModel::CurrentDefaultProfile(const IInspectable& value)
    {
        const auto profile{ winrt::unbox_value<Model::Profile>(value) };
        _Settings.WindowSettingsDefaults().DefaultProfile(profile.Guid());
    }

    winrt::Windows::Foundation::Collections::IObservableVector<Model::Profile> LaunchViewModel::DefaultProfiles() const
    {
        const auto allProfiles = _Settings.AllProfiles();

        std::vector<Model::Profile> profiles;
        profiles.reserve(allProfiles.Size());

        // Remove profiles from the selection which have been explicitly deleted.
        // We do want to show hidden profiles though, as they are just hidden
        // from menus, but still work as the startup profile for instance.
        for (const auto& profile : allProfiles)
        {
            if (!profile.Deleted() && !profile.Orphaned())
            {
                profiles.emplace_back(profile);
            }
        }

        return winrt::single_threaded_observable_vector(std::move(profiles));
    }

    winrt::Windows::Foundation::IInspectable LaunchViewModel::CurrentDefaultTerminal()
    {
        return winrt::box_value(_Settings.CurrentDefaultTerminal());
    }

    void LaunchViewModel::CurrentDefaultTerminal(const IInspectable& value)
    {
        const auto defaultTerminal{ winrt::unbox_value<Model::DefaultTerminal>(value) };
        _Settings.CurrentDefaultTerminal(defaultTerminal);
    }

    winrt::Windows::Foundation::Collections::IObservableVector<Model::DefaultTerminal> LaunchViewModel::DefaultTerminals() const
    {
        return _Settings.DefaultTerminals();
    }

    bool LaunchViewModel::StartOnUserLoginAvailable()
    {
        return IsPackaged();
    }

    safe_void_coroutine LaunchViewModel::PrepareStartOnUserLoginSettings()
    {
        if (!StartOnUserLoginAvailable())
        {
            co_return;
        }

        auto strongThis{ get_strong() };
        auto task{ co_await winrt::Windows::ApplicationModel::StartupTask::GetAsync(StartupTaskName) };
        _startOnUserLoginTask = std::move(task);
        _NotifyChanges(L"StartOnUserLoginConfigurable", L"StartOnUserLoginStatefulHelpText", L"StartOnUserLogin");
    }

    bool LaunchViewModel::StartOnUserLoginConfigurable()
    {
        if (!_startOnUserLoginTask)
        {
            return false;
        }
        namespace WAM = winrt::Windows::ApplicationModel;
        const auto state{ _startOnUserLoginTask.State() };
        // Terminal cannot change the state of the login task if it is any of the "ByUser" or "ByPolicy" states.
        return state == WAM::StartupTaskState::Disabled || state == WAM::StartupTaskState::Enabled;
    }

    winrt::hstring LaunchViewModel::StartOnUserLoginStatefulHelpText()
    {
        if (_startOnUserLoginTask)
        {
            namespace WAM = winrt::Windows::ApplicationModel;
            switch (_startOnUserLoginTask.State())
            {
            case WAM::StartupTaskState::EnabledByPolicy:
            case WAM::StartupTaskState::DisabledByPolicy:
                return winrt::hstring{ L"\uE72E " } /*lock icon*/ + RS_(L"Globals_StartOnUserLogin_UnavailableByPolicy");
            case WAM::StartupTaskState::DisabledByUser:
                return RS_(L"Globals_StartOnUserLogin_DisabledByUser");
            case WAM::StartupTaskState::Enabled:
            case WAM::StartupTaskState::Disabled:
            default:
                break; // fall through to the common case (no task, not configured, etc.)
            }
        }
        return RS_(L"Globals_StartOnUserLogin/HelpText");
    }

    bool LaunchViewModel::StartOnUserLogin()
    {
        if (!_startOnUserLoginTask)
        {
            return false;
        }
        namespace WAM = winrt::Windows::ApplicationModel;
        const auto state{ _startOnUserLoginTask.State() };
        return state == WAM::StartupTaskState::Enabled || state == WAM::StartupTaskState::EnabledByPolicy;
    }

    safe_void_coroutine LaunchViewModel::StartOnUserLogin(bool enable)
    {
        if (!_startOnUserLoginTask)
        {
            co_return;
        }

        auto strongThis{ get_strong() };
        if (enable)
        {
            co_await _startOnUserLoginTask.RequestEnableAsync();
        }
        else
        {
            _startOnUserLoginTask.Disable();
        }
        // Any of these could have changed in response to an attempt to enable (e.g. it was disabled in task manager since our last check)
        _NotifyChanges(L"StartOnUserLoginConfigurable", L"StartOnUserLoginStatefulHelpText", L"StartOnUserLogin");
    }
}
