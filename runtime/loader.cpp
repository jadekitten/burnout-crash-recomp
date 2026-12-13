#include "loader.h"
#include "kernel.h"
#include "vfs.h"
#include <file.h>
#include <image.h>
#include <xex.h>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

extern std::unordered_map<size_t, const char*> XboxKernelExports;
extern std::unordered_map<size_t, const char*> XamExports;

// Recompiled function lists of the two modules (ppc/exe and ppc/dll; regen.sh
// renames the DLL's array).
extern PPCFuncMapping PPCFuncMappings[];
extern PPCFuncMapping PPCFuncMappingsDll[];

// Shared indirect-call table, see PPC_LOOKUP_FUNC in ppc_context.h.
PPCFunc** g_funcTable = nullptr;

// Every lookup-table slot without a recompiled function points here, so a bad
// indirect call reports its target (ctr) and call site (lr) instead of jumping to null.
static void UnresolvedCall(PPCContext& ctx, uint8_t*)
{
    Fatal("indirect call to %08X (not a recompiled function), from lr=%08X",
        ctx.ctr.u32, uint32_t(ctx.lr));
}

namespace
{
    struct Module
    {
        std::string name;            // file name, e.g. "default.xex"
        Image image;
        uint32_t base = 0, size = 0, entry = 0;
        uint32_t xexHeader = 0, ldrEntry = 0;
    };

    std::vector<std::unique_ptr<Module>> g_modules;   // [0] = the title
    std::recursive_mutex g_lock;
    uint32_t g_stackSize = 0x40000;
    uint32_t g_timeStampBundle = 0;
    std::filesystem::path g_gameDir;

    // Recompiled modules this build knows: file name, load address, function list.
    struct KnownModule { const char* name; uint32_t base; PPCFuncMapping* mappings; };
    const KnownModule kKnownModules[] = {
        { "default.xex",   0x82000000, PPCFuncMappings },
        { "crash.dll.xex", 0x8A000000, PPCFuncMappingsDll },
    };

    std::string Lower(std::string s)
    {
        for (auto& c : s) c = char(tolower((unsigned char)c));
        return s;
    }

    std::string BaseName(const std::string& path)
    {
        size_t p = path.find_last_of("\\/:");
        return p == std::string::npos ? path : path.substr(p + 1);
    }

    // Guest address to store in a variable import slot.
    uint32_t KernelVariable(std::string name)
    {
        if (name.rfind("__imp__", 0) == 0) name = name.substr(7);
        static std::unordered_map<std::string, uint32_t> shared;   // one instance per variable
        if (auto it = shared.find(name); it != shared.end()) return it->second;
        uint32_t v = Memory::AllocKernel(0x200);
        shared[name] = v;
        if (name == "XboxHardwareInfo")
        {
            Store32(v + 0, 0x00000020);   // flags
            Store8(v + 4, 6);             // processors
        }
        else if (name == "KeTimeStampBundle")
            g_timeStampBundle = v;
        else if (name == "XexExecutableModuleHandle")
            Store32(v, g_modules.empty() ? 0 : g_modules[0]->ldrEntry);
        else if (name == "ExLoadedImageName")
            memcpy(GuestPtr(v), "\\Device\\Cdrom0\\default.xex", 27);
        else if (name == "VdGpuClockInMHz")
            Store32(v, 500);
        else if (name == "ExConsoleGameRegion")
            Store32(v, 0xFFFFFFFF);
        else if (name == "XboxKrnlVersion")
        {
            Store16(v + 0, 2); Store16(v + 2, 0); Store16(v + 4, 17559); Store16(v + 6, 0);
        }
        else
            LOG("variable import %s: zero-filled stand-in\n", name.c_str());
        return v;
    }

    void ResolveVariableImports(const std::vector<uint8_t>& file, const Image& image)
    {
        auto* imports = (const Xex2ImportHeader*)getOptHeaderPtr(file.data(), XEX_HEADER_IMPORT_LIBRARIES);
        if (!imports) return;

        std::vector<std::string> names;
        const char* strTable = (const char*)(imports + 1);
        size_t off = 0;
        for (uint32_t i = 0; i < imports->numImports; i++)
        {
            names.emplace_back(strTable + off);
            off += ((names.back().size() + 1) + 3) & ~size_t(3);
        }

        std::unordered_set<std::string> functionNames;
        for (auto& sym : image.symbols) functionNames.insert(sym.name);

        auto* lib = (const Xex2ImportLibrary*)((const char*)imports + sizeof(Xex2ImportHeader) + imports->sizeOfStringTable);
        for (uint32_t i = 0; i < names.size(); i++)
        {
            auto* table = names[i] == "xam.xex" ? &XamExports : names[i] == "xboxkrnl.exe" ? &XboxKernelExports : nullptr;
            if (!table) LOG("imports from %s: not resolved\n", names[i].c_str());
            auto* desc = (const Xex2ImportDescriptor*)(lib + 1);
            for (uint32_t k = 0; k < lib->numberOfImports; k++)
            {
                uint32_t thunk = desc[k].firstThunk;
                // Function code thunks were overwritten with "nop; nop; nop; blr".
                if (Load32(thunk) == 0x60000000 && Load32(thunk + 12) == 0x4E800020) continue;
                // Remaining records were byte-swapped in place by the image loader:
                // type in the top byte, ordinal in the low 16 bits.
                uint32_t raw = __builtin_bswap32(Load32(thunk));
                uint32_t type = raw >> 24, ordinal = raw & 0xFFFF;
                if (type != 0) continue;
                std::string name = "ordinal_" + std::to_string(ordinal);
                if (table)
                    if (auto it = table->find(ordinal); it != table->end()) name = it->second;
                // Import-table slots of functions also have type 0; the function
                // itself is called directly by the recompiled code.
                if (functionNames.count("__imp__" + name) || functionNames.count(name)) continue;
                uint32_t var = KernelVariable(name);
                Store32(thunk, var);
                TRACE("variable import %s!%s -> %08X\n", names[i].c_str(), name.c_str(), var);
            }
            lib = (const Xex2ImportLibrary*)((const char*)(lib + 1) + lib->numberOfImports * sizeof(Xex2ImportDescriptor));
        }
    }

    void CreateFunctionTable()
    {
        size_t slots = (PPC_FUNC_TABLE_END - PPC_FUNC_TABLE_BASE) / 4;
        g_funcTable = (PPCFunc**)VirtualAlloc(nullptr, slots * sizeof(PPCFunc*), MEM_RESERVE, PAGE_READWRITE);
        if (!g_funcTable) Fatal("cannot reserve the function table");
    }

    // Commits and fills the table slots of a module's code sections.
    size_t RegisterFunctions(const Module& m, PPCFuncMapping* mappings)
    {
        for (auto& s : m.image.sections)
        {
            if (!(s.flags & SectionFlags_Code)) continue;
            uint32_t start = uint32_t(s.base), end = uint32_t(s.base + s.size);
            if (start < PPC_FUNC_TABLE_BASE || end > PPC_FUNC_TABLE_END)
                Fatal("%s: code %08X-%08X outside the function table", m.name.c_str(), start, end);
            PPCFunc** first = &g_funcTable[(start - PPC_FUNC_TABLE_BASE) >> 2];
            PPCFunc** last = &g_funcTable[(end - PPC_FUNC_TABLE_BASE + 3) >> 2];
            if (!VirtualAlloc(first, (last - first) * sizeof(PPCFunc*), MEM_COMMIT, PAGE_READWRITE))
                Fatal("cannot commit the function table for %s", m.name.c_str());
            for (PPCFunc** p = first; p < last; p++) *p = UnresolvedCall;
        }
        size_t n = 0;
        for (PPCFuncMapping* f = mappings; f->host; f++, n++)
            PPC_LOOKUP_FUNC(g_base, f->guest) = f->host;
        return n;
    }

    Module* MapModule(const std::filesystem::path& hostPath, const std::string& name)
    {
        const KnownModule* known = nullptr;
        for (auto& k : kKnownModules)
            if (Lower(name) == k.name) known = &k;
        if (!known)
        {
            LOG("load module %s: not part of this build (no recompiled code)\n", name.c_str());
            return nullptr;
        }

        std::vector<uint8_t> file = LoadFile(hostPath);
        if (file.empty()) { LOG("cannot read %s\n", hostPath.string().c_str()); return nullptr; }

        auto m = std::make_unique<Module>();
        m->name = Lower(name);
        m->image = Image::ParseImage(file.data(), file.size());
        if (!m->image.data) Fatal("cannot load %s", hostPath.string().c_str());
        m->base = uint32_t(m->image.base);
        m->size = m->image.size;
        m->entry = uint32_t(m->image.entry_point);
        if (m->base != known->base)
            Fatal("%s is at %08X, the recompiled code expects %08X", name.c_str(), m->base, known->base);

        Memory::Commit(m->base, m->size);
        memcpy(GuestPtr(m->base), m->image.data.get(), m->size);
        size_t mapped = RegisterFunctions(*m, known->mappings);

        // Guest copy of the XEX header and a loader entry for the module handle.
        uint32_t headerSize = __builtin_bswap32(*(const uint32_t*)(file.data() + 8));
        m->xexHeader = Memory::AllocKernel(headerSize, 0x10);
        memcpy(GuestPtr(m->xexHeader), file.data(), headerSize);
        m->ldrEntry = Memory::AllocKernel(0x100, 0x10);
        Store32(m->ldrEntry + 0x18, m->base);
        Store32(m->ldrEntry + 0x1C, m->base);
        Store32(m->ldrEntry + 0x20, m->size);
        Store32(m->ldrEntry + 0x3C, m->entry);
        Store32(m->ldrEntry + 0x58, m->xexHeader);

        bool first = g_modules.empty();
        if (first)
            if (auto* stack = (const be<uint32_t>*)getOptHeaderPtr(file.data(), XEX_HEADER_DEFAULT_STACK_SIZE))
                g_stackSize = *stack;

        g_modules.push_back(std::move(m));
        Module* mod = g_modules.back().get();
        ResolveVariableImports(file, mod->image);
        LOG("loaded %s at %08X: entry %08X, %zu functions\n", name.c_str(), mod->base, mod->entry, mapped);
        return mod;
    }

    Module* ByHandle(uint32_t handle)
    {
        if (handle == 0 || handle == 0xFFFFFFFF) return g_modules.empty() ? nullptr : g_modules[0].get();
        for (auto& m : g_modules)
            if (m->ldrEntry == handle || m->base == handle) return m.get();
        return nullptr;
    }
}

namespace Loader
{
    void Load(const std::filesystem::path& xexPath)
    {
        std::lock_guard lock(g_lock);
        g_gameDir = xexPath.parent_path();
        CreateFunctionTable();
        if (!MapModule(xexPath, "default.xex")) Fatal("cannot load %s", xexPath.string().c_str());
    }

    uint32_t LoadModule(const std::string& guestPath, uint32_t& entry)
    {
        std::lock_guard lock(g_lock);
        entry = 0;
        std::string name = BaseName(guestPath);
        for (auto& m : g_modules)
            if (m->name == Lower(name)) return m->ldrEntry;

        std::filesystem::path host = Vfs::Resolve(guestPath);
        if (host.empty() || !std::filesystem::exists(host))
        {
            // Fall back to the same relative path inside the game folder.
            std::string rel = guestPath;
            if (size_t p = rel.find(":\\"); p != std::string::npos) rel = rel.substr(p + 2);
            host = g_gameDir / rel;
        }
        Module* m = MapModule(host, name);
        if (!m) return 0;
        entry = m->entry;
        return m->ldrEntry;
    }

    uint32_t EntryPoint() { return g_modules.empty() ? 0 : g_modules[0]->entry; }
    uint32_t XexHeader() { return g_modules.empty() ? 0 : g_modules[0]->xexHeader; }
    uint32_t DefaultStackSize() { return g_stackSize; }

    uint32_t XexHeaderOf(uint32_t moduleHandle)
    {
        Module* m = ByHandle(moduleHandle);
        return m ? m->xexHeader : 0;
    }

    uint32_t XexHeaderField(uint32_t headerBase, uint32_t key)
    {
        uint32_t count = Load32(headerBase + 0x14);
        for (uint32_t i = 0; i < count; i++)
        {
            uint32_t e = headerBase + 0x18 + i * 8;
            if (Load32(e) != key) continue;
            if ((key & 0xFF) == 0) return Load32(e + 4);    // value
            if ((key & 0xFF) == 1) return e + 4;            // address of value
            return headerBase + Load32(e + 4);              // offset into header
        }
        return 0;
    }

    uint32_t ModuleHandle(const std::string& name)
    {
        std::lock_guard lock(g_lock);
        if (name.empty()) return g_modules.empty() ? 0 : g_modules[0]->ldrEntry;
        std::string n = Lower(BaseName(name));
        for (auto& m : g_modules)
            if (m->name == n) return m->ldrEntry;
        LOG("XexGetModuleHandle('%s'): not loaded\n", name.c_str());
        return 0;
    }

    uint32_t ProcedureAddress(uint32_t moduleHandle, uint32_t ordinal)
    {
        std::lock_guard lock(g_lock);
        Module* m = ByHandle(moduleHandle);
        if (!m) return 0;
        // XEX export table, pointed to by the security info (+0x160). The PE's own
        // .edata lies past the image the XEX contains and is not mapped.
        // Layout: magic[3] ("H\0\0\0", "\0HVE", "H\0\0\0"), module number[2],
        // version[3], image base >> 16, count, first ordinal, offsets[count].
        uint32_t security = m->xexHeader + Load32(m->xexHeader + 0x10);
        uint32_t table = Load32(security + 0x160);
        if (!table || Load32(table) != 0x48000000 || Load32(table + 4) != 0x00485645) return 0;
        uint32_t hi = Load32(table + 32), count = Load32(table + 36), first = Load32(table + 40);
        if (ordinal < first || ordinal - first >= count) return 0;
        uint32_t off = Load32(table + 44 + 4 * (ordinal - first));
        return off ? off + (hi << 16) : 0;
    }

    bool FindSection(uint32_t moduleHandle, const std::string& name, uint32_t& addr, uint32_t& size)
    {
        Module* m = ByHandle(moduleHandle);
        if (!m) return false;
        for (auto& s : m->image.sections)
        {
            if (s.name == name)
            {
                addr = uint32_t(s.base);
                size = s.size;
                return true;
            }
        }
        // XEX resources (header field 0x2FF: total size, then {name[8], address, size}),
        // e.g. the title's XDBF "58410B5D".
        if (uint32_t info = m->xexHeader ? XexHeaderField(m->xexHeader, 0x000002FF) : 0)
        {
            uint32_t total = Load32(info);
            for (uint32_t e = info + 4; e + 16 <= info + total; e += 16)
            {
                char n[9] = {};
                memcpy(n, GuestPtr<char>(e), 8);
                if (name == n)
                {
                    addr = Load32(e + 8);
                    size = Load32(e + 12);
                    return true;
                }
            }
        }
        return false;
    }

    bool FindSection(const std::string& name, uint32_t& addr, uint32_t& size)
    {
        return FindSection(0, name, addr, size);
    }

    bool ImageRegion(uint32_t addr, uint32_t& base, uint32_t& size)
    {
        for (auto& m : g_modules)
        {
            if (addr >= m->base && addr - m->base < m->size)
            {
                base = m->base;
                size = m->size;
                return true;
            }
        }
        return false;
    }

    void StartTimeStampThread()
    {
        if (!g_timeStampBundle) return;
        std::thread([]
        {
            SetThreadDescription(GetCurrentThread(), L"KeTimeStampBundle");
            uint64_t start = GetTickCount64();
            for (;;)
            {
                // KTIME_STAMP_BUNDLE: InterruptTime u64, SystemTime u64, TickCount u32
                uint64_t ms = GetTickCount64() - start;
                Store64(g_timeStampBundle + 0, ms * 10000);
                Store64(g_timeStampBundle + 8, uint64_t(Kernel::NowNt()));
                Store32(g_timeStampBundle + 16, uint32_t(ms));
                Sleep(1);
            }
        }).detach();
    }
}

PPCFunc* LookupGuestFunction(uint32_t addr)
{
    if (addr < PPC_FUNC_TABLE_BASE || addr >= PPC_FUNC_TABLE_END || (addr & 3)) return nullptr;
    // Slots outside a loaded module's code are not committed.
    MEMORY_BASIC_INFORMATION mbi;
    PPCFunc** slot = &PPC_LOOKUP_FUNC(g_base, addr);
    if (!VirtualQuery(slot, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return nullptr;
    PPCFunc* f = *slot;
    return f == UnresolvedCall ? nullptr : f;
}

void GuestCall(PPCContext& ctx, uint32_t addr)
{
    PPCFunc* f = LookupGuestFunction(addr);
    if (!f) Fatal("call to unknown guest function %08X", addr);
    f(ctx, g_base);
}
