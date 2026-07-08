#include "memory_reader.h"
#include <iostream>

MemoryReader::MemoryReader(DWORD pid) {
    hProcess = OpenProcess(PROCESS_VM_READ, FALSE, pid);
    if (!hProcess) {
        std::cerr << "[!] Failed to open process. Error: " << GetLastError() << std::endl;
    }
}

MemoryReader::~MemoryReader() {
    if (hProcess) CloseHandle(hProcess);
}

bool MemoryReader::ReadFloat(uintptr_t address, float& outValue) const {
    if (!hProcess) return false;
    SIZE_T bytesRead;
    if (ReadProcessMemory(hProcess, (LPCVOID)address, &outValue, sizeof(float), &bytesRead) && bytesRead == sizeof(float)) {
        return true;
    }
    return false;
}

bool MemoryReader::ReadFloatRelative(uintptr_t baseAddress, uintptr_t offset, float& outValue) const {
    return ReadFloat(baseAddress + offset, outValue);
}

bool MemoryReader::ReadFloatPointerChain(uintptr_t baseAddress, uintptr_t baseOffset, const std::vector<uintptr_t>& offsets, float& outValue) const {
    return ReadFloatPointerPath(baseAddress + baseOffset, offsets, outValue);
}

bool MemoryReader::ReadFloatPointerPath(uintptr_t startAddress, const std::vector<uintptr_t>& offsets, float& outValue) const {
    if (!hProcess) return false;

    uintptr_t currentAddr = startAddress;
    uintptr_t ptrValue = 0;
    SIZE_T bytesRead;

    if (!ReadProcessMemory(hProcess, (LPCVOID)currentAddr, &ptrValue, sizeof(uintptr_t), &bytesRead) || bytesRead != sizeof(uintptr_t)) {
        return false;
    }
    if (ptrValue == 0) return false;

    for (size_t i = 0; i < offsets.size(); ++i) {
        currentAddr = ptrValue + offsets[i];
        if (i == offsets.size() - 1) {
            float val;
            if (!ReadProcessMemory(hProcess, (LPCVOID)currentAddr, &val, sizeof(float), &bytesRead) || bytesRead != sizeof(float)) {
                return false;
            }
            outValue = val;
            return true;
        }
        else {
            if (!ReadProcessMemory(hProcess, (LPCVOID)currentAddr, &ptrValue, sizeof(uintptr_t), &bytesRead) || bytesRead != sizeof(uintptr_t)) {
                return false;
            }
            if (ptrValue == 0) return false;
        }
    }
    return false;
}
