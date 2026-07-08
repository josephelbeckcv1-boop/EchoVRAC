#pragma once
#include <Windows.h>
#include <TlHelp32.h>
#include <string>
#include <vector>

DWORD FindProcessId(const std::string& processName);
uintptr_t GetModuleBaseAddress(DWORD pid, const std::string& moduleName);
uintptr_t GetPrimaryThreadStackBase(DWORD pid);
bool TerminateProcessById(DWORD pid);
bool IsProcessRunning(DWORD pid);
std::vector<std::string> GetProcessModulePaths(DWORD pid);
