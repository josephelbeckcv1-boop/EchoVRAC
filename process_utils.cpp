#include "process_utils.h"
#include <iostream>
#include <vector>
#include <winternl.h>

#pragma comment(lib, "ntdll.lib")

typedef NTSTATUS(NTAPI* NtQueryInformationThreadPtr)(
    HANDLE,
    THREADINFOCLASS,
    PVOID,
    ULONG,
    PULONG
);

typedef struct _THREAD_BASIC_INFORMATION_LOCAL {
    NTSTATUS ExitStatus;
    PVOID TebBaseAddress;
    CLIENT_ID ClientId;
    ULONG_PTR AffinityMask;
    LONG Priority;
    LONG BasePriority;
} THREAD_BASIC_INFORMATION_LOCAL;

DWORD FindProcessId(const std::string& processName) {
    DWORD pid = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32 entry;
    entry.dwSize = sizeof(PROCESSENTRY32);
    if (Process32First(snapshot, &entry)) {
        do {
            if (processName == entry.szExeFile) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

uintptr_t GetModuleBaseAddress(DWORD pid, const std::string& moduleName) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32 entry;
    entry.dwSize = sizeof(MODULEENTRY32);
    uintptr_t base = 0;
    if (Module32First(snapshot, &entry)) {
        do {
            if (moduleName == entry.szModule) {
                base = (uintptr_t)entry.modBaseAddr;
                break;
            }
        } while (Module32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return base;
}

uintptr_t GetPrimaryThreadStackBase(DWORD pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    THREADENTRY32 threadEntry;
    threadEntry.dwSize = sizeof(THREADENTRY32);
    DWORD threadId = 0;

    if (Thread32First(snapshot, &threadEntry)) {
        do {
            if (threadEntry.th32OwnerProcessID == pid) {
                threadId = threadEntry.th32ThreadID;
                break;
            }
        } while (Thread32Next(snapshot, &threadEntry));
    }
    CloseHandle(snapshot);

    if (threadId == 0) return 0;

    HANDLE threadHandle = OpenThread(THREAD_QUERY_INFORMATION, FALSE, threadId);
    if (!threadHandle) return 0;

    HANDLE processHandle = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!processHandle) {
        CloseHandle(threadHandle);
        return 0;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    NtQueryInformationThreadPtr ntQueryInformationThread =
        (NtQueryInformationThreadPtr)GetProcAddress(ntdll, "NtQueryInformationThread");
    if (!ntQueryInformationThread) {
        CloseHandle(processHandle);
        CloseHandle(threadHandle);
        return 0;
    }

    THREAD_BASIC_INFORMATION_LOCAL basicInfo = {};
    NTSTATUS status = ntQueryInformationThread(
        threadHandle,
        (THREADINFOCLASS)0,
        &basicInfo,
        sizeof(basicInfo),
        nullptr
    );

    uintptr_t stackBase = 0;
    if (status >= 0 && basicInfo.TebBaseAddress) {
        NT_TIB tib = {};
        SIZE_T bytesRead = 0;
        if (ReadProcessMemory(processHandle, basicInfo.TebBaseAddress, &tib, sizeof(tib), &bytesRead) &&
            bytesRead == sizeof(tib)) {
            stackBase = (uintptr_t)tib.StackBase;
        }
    }

    CloseHandle(processHandle);
    CloseHandle(threadHandle);
    return stackBase;
}

bool TerminateProcessById(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!process) return false;

    const BOOL terminated = TerminateProcess(process, 0);
    if (terminated) {
        WaitForSingleObject(process, 5000);
    }

    CloseHandle(process);
    return terminated == TRUE;
}

bool IsProcessRunning(DWORD pid) {
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return false;

    const DWORD waitResult = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return waitResult == WAIT_TIMEOUT;
}

std::vector<std::string> GetProcessModulePaths(DWORD pid) {
    std::vector<std::string> modules;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) return modules;

    MODULEENTRY32 entry;
    entry.dwSize = sizeof(MODULEENTRY32);
    if (Module32First(snapshot, &entry)) {
        do {
            modules.push_back(entry.szExePath);
        } while (Module32Next(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return modules;
}
