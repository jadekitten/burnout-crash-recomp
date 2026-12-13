#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace Loader
{
    // Maps the title executable (DEFAULT.XEX) into guest memory, creates the
    // shared indirect-call table and resolves variable imports.
    void Load(const std::filesystem::path& xexPath);

    // Maps a further module (XexLoadImage), e.g. game:\DLL\CRASH.DLL.XEX.
    // Returns its module handle (0 on failure) and, in entry, its entry point
    // (0 when the module was already loaded and needs no attach call).
    uint32_t LoadModule(const std::string& guestPath, uint32_t& entry);

    uint32_t EntryPoint();
    uint32_t DefaultStackSize();

    uint32_t XexHeaderField(uint32_t headerBase, uint32_t key);
    uint32_t XexHeader();                              // guest copy of the title's XEX header
    uint32_t XexHeaderOf(uint32_t moduleHandle);       // 0 = unknown handle
    uint32_t ModuleHandle(const std::string& name);   // "" = the title
    // Export by ordinal (PE export directory of the module image); 0 if absent.
    uint32_t ProcedureAddress(uint32_t moduleHandle, uint32_t ordinal);
    // Section or XEX resource of a module (handle 0 = the title).
    bool FindSection(uint32_t moduleHandle, const std::string& name, uint32_t& addr, uint32_t& size);
    bool FindSection(const std::string& name, uint32_t& addr, uint32_t& size);
    // Image containing addr, for NtQueryVirtualMemory.
    bool ImageRegion(uint32_t addr, uint32_t& base, uint32_t& size);

    // KeTimeStampBundle is refreshed by a background thread.
    void StartTimeStampThread();
}
