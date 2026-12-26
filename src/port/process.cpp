// SlyCooperDefinitive — programas auxiliares do launcher (o ampliador de texturas e vídeos), sem janela.
#include "port_process.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>

namespace fs = std::filesystem;

int PortRunHidden(const fs::path& program, const std::wstring& arguments, const fs::path& folder, const std::atomic<bool>& stop,
                  const std::function<void()>& watch)
{
    std::wstring line = L"\"" + program.wstring() + L"\" " + arguments;
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                        folder.c_str(), &si, &pi)) {
        std::fprintf(stderr, "[launcher] não abriu %ls (%lu)\n", program.c_str(), GetLastError());
        CloseHandle(job);
        return -1;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    DWORD code = DWORD(-1);
    for (;;) {
        const bool ended = WaitForSingleObject(pi.hProcess, 200) == WAIT_OBJECT_0;
        if (watch) watch();
        if (ended) { GetExitCodeProcess(pi.hProcess, &code); break; }
        if (stop) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); break; }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(job);
    return int(code);
}
