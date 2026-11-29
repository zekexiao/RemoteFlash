#pragma once

#include <QtGlobal>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace remoteflash {

// Puts one child process into the process-wide kill-on-close job. The job
// handle is intentionally never closed: when the control center dies for any
// reason (including TerminateProcess), Windows closes it and takes every
// assigned child along.
inline bool assignToKillOnCloseJob(qint64 pid) {
#ifdef Q_OS_WIN
    if (pid <= 0)
        return false;
    static HANDLE job = [] {
        HANDLE h = CreateJobObjectW(nullptr, nullptr);
        if (!h)
            return static_cast<HANDLE>(nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            CloseHandle(h);
            return static_cast<HANDLE>(nullptr);
        }
        return h;
    }();
    if (!job)
        return false;
    HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!process)
        return false;
    const bool ok = AssignProcessToJobObject(job, process) != FALSE;
    CloseHandle(process);
    return ok;
#else
    (void)pid;
    return true;
#endif
}

}  // namespace remoteflash
