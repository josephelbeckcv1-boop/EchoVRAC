#pragma once
#include <Windows.h>
#include <string>
#include <vector>

class MemoryReader {
public:
    MemoryReader(DWORD pid);
    ~MemoryReader();

    bool ReadFloat(uintptr_t address, float& outValue) const;
    bool ReadFloatRelative(uintptr_t baseAddress, uintptr_t offset, float& outValue) const;
    bool ReadFloatPointerChain(uintptr_t baseAddress, uintptr_t baseOffset, const std::vector<uintptr_t>& offsets, float& outValue) const;
    bool ReadFloatPointerPath(uintptr_t startAddress, const std::vector<uintptr_t>& offsets, float& outValue) const;
    bool IsValid() const { return hProcess != nullptr; }

private:
    HANDLE hProcess;
};
