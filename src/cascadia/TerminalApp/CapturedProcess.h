// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace winrt::TerminalApp::implementation
{
    enum class CommandStatus
    {
        Completed,
        TimedOut,
        LaunchFailed,
        OutputLimitExceeded,
    };

    struct CommandOutput
    {
        CommandStatus Status{ CommandStatus::LaunchFailed };
        uint32_t ExitCode{};
        std::string Stdout;
        std::string Stderr;
    };

    // Runs a resolved executable with bounded output, a deadline and process-tree cleanup.
    CommandOutput RunCapturedProcess(const std::filesystem::path& executable, std::wstring commandLine,
                                     const wchar_t* workingDirectory, void* environment,
                                     std::chrono::steady_clock::time_point deadline, size_t maxStdout, size_t maxStderr) noexcept;
}
