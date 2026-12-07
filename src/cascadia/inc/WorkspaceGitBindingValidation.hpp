// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>

namespace winrt::Microsoft::Terminal::WorkspaceGitBindingValidation
{
    inline constexpr size_t DefaultMaxBranchRefCharacters{ 1024 };
    inline constexpr int64_t MaximumUnixMilliseconds{ 253402300799999ll }; // 9999-12-31T23:59:59.999Z

    struct BindingFieldsView
    {
        std::wstring_view RepositoryRoot;
        std::wstring_view WorktreePath;
        std::wstring_view CommonGitDirectory;
        std::wstring_view GitDirectory;
        std::wstring_view BranchRef;
        std::wstring_view Head;
        int64_t CapturedAt{};
    };

    inline bool HasControlCharacter(const std::wstring_view value) noexcept
    {
        return std::ranges::any_of(value, [](const wchar_t ch) {
            return ch < L' ' || ch == 0x7f;
        });
    }

    inline bool IsAsciiDriveLetter(const wchar_t ch) noexcept
    {
        return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
    }

    inline bool HasParentTraversal(const std::filesystem::path& path)
    {
        for (const auto& component : path)
        {
            if (component.native() == L"..")
            {
                return true;
            }
        }
        return false;
    }

    inline bool IsValidAbsoluteWindowsPath(const std::wstring_view value, const size_t maxCharacters) noexcept
    try
    {
        if (value.size() < 3 ||
            value.size() > maxCharacters ||
            value.find(L'\0') != std::wstring_view::npos ||
            HasControlCharacter(value) ||
            !IsAsciiDriveLetter(value[0]) ||
            value[1] != L':' ||
            (value[2] != L'\\' && value[2] != L'/') ||
            value.find(L"://") != std::wstring_view::npos)
        {
            return false;
        }
        return !HasParentTraversal(std::filesystem::path{ value });
    }
    catch (...)
    {
        return false;
    }

    inline bool SameWindowsPath(const std::filesystem::path& left, const std::filesystem::path& right) noexcept
    try
    {
        auto normalize = [](const std::filesystem::path& path) {
            auto text = path.lexically_normal().native();
            std::ranges::replace(text, L'/', L'\\');
            while (text.size() > 3 && text.back() == L'\\')
            {
                text.pop_back();
            }
            return text;
        };
        const auto lhs = normalize(left);
        const auto rhs = normalize(right);
        if (lhs.empty() || rhs.empty() ||
            lhs.size() > static_cast<size_t>(std::numeric_limits<int>::max()) ||
            rhs.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
        {
            return false;
        }
        return CompareStringOrdinal(lhs.data(),
                                    static_cast<int>(lhs.size()),
                                    rhs.data(),
                                    static_cast<int>(rhs.size()),
                                    TRUE) == CSTR_EQUAL;
    }
    catch (...)
    {
        return false;
    }

    inline bool IsValidHeadObjectId(const std::wstring_view value) noexcept
    {
        if (value.size() != 40 && value.size() != 64)
        {
            return false;
        }
        return std::ranges::all_of(value, [](const wchar_t ch) {
            return (ch >= L'0' && ch <= L'9') ||
                   (ch >= L'a' && ch <= L'f') ||
                   (ch >= L'A' && ch <= L'F');
        });
    }

    inline bool IsValidBranchRef(const std::wstring_view value,
                                 const size_t maxRefCharacters = DefaultMaxBranchRefCharacters) noexcept
    {
        return value.empty() ||
               (value.size() <= maxRefCharacters &&
                value.find(L'\0') == std::wstring_view::npos &&
                value.starts_with(L"refs/") &&
                !HasControlCharacter(value));
    }

    inline bool IsValidUnixTimestampMs(const int64_t value) noexcept
    {
        return value >= 0 && value <= MaximumUnixMilliseconds;
    }

    inline bool IsValidBinding(const BindingFieldsView& binding,
                               const size_t maxPathCharacters,
                               const size_t maxRefCharacters = DefaultMaxBranchRefCharacters) noexcept
    try
    {
        if (!IsValidAbsoluteWindowsPath(binding.RepositoryRoot, maxPathCharacters) ||
            !IsValidAbsoluteWindowsPath(binding.WorktreePath, maxPathCharacters) ||
            !IsValidAbsoluteWindowsPath(binding.CommonGitDirectory, maxPathCharacters) ||
            !IsValidAbsoluteWindowsPath(binding.GitDirectory, maxPathCharacters) ||
            !IsValidBranchRef(binding.BranchRef, maxRefCharacters) ||
            !IsValidHeadObjectId(binding.Head) ||
            !IsValidUnixTimestampMs(binding.CapturedAt))
        {
            return false;
        }

        const std::filesystem::path repositoryRoot{ binding.RepositoryRoot };
        const std::filesystem::path commonGitDir{ binding.CommonGitDirectory };
        return SameWindowsPath(repositoryRoot, commonGitDir.parent_path());
    }
    catch (...)
    {
        return false;
    }
}
