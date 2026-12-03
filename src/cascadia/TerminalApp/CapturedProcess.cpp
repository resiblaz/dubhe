// Copyright (c) Microsoft Corporation.
// Licensed under the MIT license.

#include "pch.h"
#include "CapturedProcess.h"

namespace winrt::TerminalApp::implementation
{
    CommandOutput RunCapturedProcess(const std::filesystem::path& executable, std::wstring commandLine,
                                     const wchar_t* workingDirectory, void* environment,
                                     std::chrono::steady_clock::time_point deadline,
                                     size_t maxStdout, size_t maxStderr) noexcept
    {
        constexpr DWORD ProcessCleanupMilliseconds{ 1000 };
        CommandOutput result;
        try
        {
            SECURITY_ATTRIBUTES securityAttributes{
                .nLength = sizeof(SECURITY_ATTRIBUTES),
                .lpSecurityDescriptor = nullptr,
                .bInheritHandle = TRUE,
            };
            wil::unique_handle stdoutRead;
            wil::unique_handle stdoutWrite;
            wil::unique_handle stderrRead;
            wil::unique_handle stderrWrite;
            wil::unique_handle nullInput{ CreateFileW(L"NUL",
                                                       GENERIC_READ,
                                                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                       &securityAttributes,
                                                       OPEN_EXISTING,
                                                       FILE_ATTRIBUTE_NORMAL,
                                                       nullptr) };
            if (!nullInput ||
                !CreatePipe(stdoutRead.addressof(), stdoutWrite.addressof(), &securityAttributes, 0) ||
                !CreatePipe(stderrRead.addressof(), stderrWrite.addressof(), &securityAttributes, 0) ||
                !SetHandleInformation(stdoutRead.get(), HANDLE_FLAG_INHERIT, 0) ||
                !SetHandleInformation(stderrRead.get(), HANDLE_FLAG_INHERIT, 0))
            {
                return result;
            }

            STARTUPINFOEXW startupInfo{};
            startupInfo.StartupInfo.cb = sizeof(startupInfo);
            startupInfo.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            startupInfo.StartupInfo.hStdInput = nullInput.get();
            startupInfo.StartupInfo.hStdOutput = stdoutWrite.get();
            startupInfo.StartupInfo.hStdError = stderrWrite.get();

            SIZE_T attributeListSize{};
            InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeListSize);
            if (attributeListSize == 0)
            {
                return result;
            }
            std::vector<std::byte> attributeListStorage(attributeListSize);
            startupInfo.lpAttributeList = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributeListStorage.data());
            if (!InitializeProcThreadAttributeList(startupInfo.lpAttributeList, 1, 0, &attributeListSize))
            {
                return result;
            }
            const auto deleteAttributeList = wil::scope_exit([&]() noexcept {
                DeleteProcThreadAttributeList(startupInfo.lpAttributeList);
            });

            HANDLE inheritedHandles[]{ nullInput.get(), stdoutWrite.get(), stderrWrite.get() };
            if (!UpdateProcThreadAttribute(startupInfo.lpAttributeList,
                                           0,
                                           PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                           inheritedHandles,
                                           sizeof(inheritedHandles),
                                           nullptr,
                                           nullptr))
            {
                return result;
            }

            wil::unique_handle job{ CreateJobObjectW(nullptr, nullptr) };
            if (!job)
            {
                return result;
            }
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobLimits{};
            jobLimits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jobLimits, sizeof(jobLimits)))
            {
                return result;
            }

            if (commandLine.empty())
            {
                return result;
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                result.Status = CommandStatus::TimedOut;
                return result;
            }
            PROCESS_INFORMATION processInformation{};
            if (!CreateProcessW(executable.c_str(),
                                commandLine.data(),
                                nullptr,
                                nullptr,
                                TRUE,
                                CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                environment,
                                workingDirectory,
                                &startupInfo.StartupInfo,
                                &processInformation))
            {
                return result;
            }

            wil::unique_handle process{ processInformation.hProcess };
            wil::unique_handle thread{ processInformation.hThread };
            stdoutWrite.reset();
            stderrWrite.reset();
            nullInput.reset();
            if (!AssignProcessToJobObject(job.get(), process.get()))
            {
                TerminateProcess(process.get(), ERROR_PROCESS_ABORTED);
                WaitForSingleObject(process.get(), ProcessCleanupMilliseconds);
                return result;
            }
            if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
            {
                TerminateJobObject(job.get(), ERROR_PROCESS_ABORTED);
                WaitForSingleObject(process.get(), ProcessCleanupMilliseconds);
                return result;
            }

            std::atomic_bool outputExceeded{};
            const auto pump = [&](const HANDLE pipe, std::string& output, const size_t maximumBytes) noexcept {
                try
                {
                    std::array<char, 4096> buffer{};
                    for (;;)
                    {
                        DWORD bytesRead{};
                        if (!ReadFile(pipe, buffer.data(), gsl::narrow<DWORD>(buffer.size()), &bytesRead, nullptr) || bytesRead == 0)
                        {
                            return;
                        }
                        if (bytesRead > maximumBytes - std::min(output.size(), maximumBytes))
                        {
                            outputExceeded.store(true, std::memory_order_release);
                            TerminateJobObject(job.get(), ERROR_BUFFER_OVERFLOW);
                            return;
                        }
                        output.append(buffer.data(), bytesRead);
                    }
                }
                catch (...)
                {
                    outputExceeded.store(true, std::memory_order_release);
                    TerminateJobObject(job.get(), ERROR_NOT_ENOUGH_MEMORY);
                }
            };

            std::thread stdoutThread;
            std::thread stderrThread;
            try
            {
                stdoutThread = std::thread{ pump,
                                            stdoutRead.get(),
                                            std::ref(result.Stdout),
                                            maxStdout };
                stderrThread = std::thread{ pump,
                                            stderrRead.get(),
                                            std::ref(result.Stderr),
                                            maxStderr };
            }
            catch (...)
            {
                TerminateJobObject(job.get(), ERROR_PROCESS_ABORTED);
                if (stdoutThread.joinable())
                {
                    CancelSynchronousIo(stdoutThread.native_handle());
                    stdoutThread.join();
                }
                WaitForSingleObject(process.get(), ProcessCleanupMilliseconds);
                return result;
            }

            const auto now = std::chrono::steady_clock::now();
            const auto remaining = now < deadline ?
                                       std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now),
                                                std::chrono::milliseconds{ 1 }) :
                                       std::chrono::milliseconds::zero();
            const auto waitMilliseconds = gsl::narrow<DWORD>(remaining.count());
            const auto wait = WaitForSingleObject(process.get(), waitMilliseconds);
            DWORD exitCode{ ERROR_PROCESS_ABORTED };
            if (wait == WAIT_OBJECT_0)
            {
                GetExitCodeProcess(process.get(), &exitCode);
            }
            TerminateJobObject(job.get(), wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_PROCESS_ABORTED);
            WaitForSingleObject(process.get(), ProcessCleanupMilliseconds);

            if (stdoutThread.joinable())
            {
                stdoutThread.join();
            }
            if (stderrThread.joinable())
            {
                stderrThread.join();
            }

            result.ExitCode = exitCode;
            if (outputExceeded.load(std::memory_order_acquire))
            {
                result.Status = CommandStatus::OutputLimitExceeded;
            }
            else if (wait == WAIT_TIMEOUT || remaining == std::chrono::milliseconds::zero())
            {
                result.Status = CommandStatus::TimedOut;
            }
            else if (wait == WAIT_OBJECT_0)
            {
                result.Status = CommandStatus::Completed;
            }
            return result;
        }
        catch (...)
        {
            return result;
        }
    }
}
