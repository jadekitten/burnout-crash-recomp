// Rtl string helpers, the CRT printf family, XEX/module queries, config,
// crypto and debug exports.
#include "kernel.h"
#include "loader.h"
#include <TinySHA1.hpp>
#include <windows.h>

// ---------------------------------------------------------------------------
// printf over guest arguments. Each argument is one 8-byte slot (registers
// r3..r10, then the caller's stack); a va_list points at such slots.
// ---------------------------------------------------------------------------
namespace
{
    struct ArgSource
    {
        PPCContext* ctx = nullptr;   // register/stack arguments
        int index = 0;
        uint32_t vaList = 0;         // or a guest va_list

        uint64_t Next()
        {
            if (ctx) return GuestArg(*ctx, index++);
            uint64_t v = Load64(vaList + 8 * index);
            index++;
            return v;
        }
    };

    // Format string and output are both handled as UTF-16 code units; narrow
    // callers convert byte-for-byte. `wide` selects MS semantics for %s/%S.
    std::u16string Format(const std::u16string& fmt, ArgSource& args, bool wide)
    {
        std::u16string out;
        auto appendAscii = [&](const char* s) { while (*s) out += char16_t((unsigned char)*s++); };

        for (size_t i = 0; i < fmt.size(); i++)
        {
            char16_t c = fmt[i];
            if (c != '%') { out += c; continue; }
            if (i + 1 < fmt.size() && fmt[i + 1] == '%') { out += '%'; i++; continue; }

            std::string spec = "%";
            size_t j = i + 1;
            while (j < fmt.size() && strchr("-+ #0", (char)fmt[j])) spec += (char)fmt[j++];
            auto readNum = [&]()
            {
                if (j < fmt.size() && fmt[j] == '*') { spec += std::to_string(int32_t(args.Next())); j++; return; }
                while (j < fmt.size() && fmt[j] >= '0' && fmt[j] <= '9') spec += (char)fmt[j++];
            };
            readNum();
            int precision = -1;
            if (j < fmt.size() && fmt[j] == '.')
            {
                spec += '.'; j++;
                size_t before = spec.size();
                readNum();
                precision = spec.size() > before ? atoi(spec.c_str() + before) : 0;
            }
            int size = 0; // 0 default, 1 h, 2 l, 3 ll/I64
            bool longDouble = false;
            for (;;)
            {
                if (j >= fmt.size()) break;
                char16_t m = fmt[j];
                if (m == 'h') { size = 1; j++; }
                else if (m == 'l') { size = (size == 2) ? 3 : 2; j++; }
                else if (m == 'L') { longDouble = true; j++; }
                else if (m == 'I' && j + 2 < fmt.size() && fmt[j + 1] == '6' && fmt[j + 2] == '4') { size = 3; j += 3; }
                else if (m == 'I' && j + 2 < fmt.size() && fmt[j + 1] == '3' && fmt[j + 2] == '2') { size = 0; j += 3; }
                else if (m == 'z' || m == 't' || m == 'j') { j++; }
                else break;
            }
            if (j >= fmt.size()) break;
            char conv = (char)fmt[j];
            i = j;

            char buf[512];
            switch (conv)
            {
            case 'd': case 'i':
            {
                uint64_t v = args.Next();
                if (size == 3) snprintf(buf, sizeof(buf), (spec + "lld").c_str(), (long long)v);
                else if (size == 1) snprintf(buf, sizeof(buf), (spec + "d").c_str(), int(int16_t(v)));
                else snprintf(buf, sizeof(buf), (spec + "d").c_str(), int32_t(v));
                appendAscii(buf);
                break;
            }
            case 'u': case 'x': case 'X': case 'o':
            {
                uint64_t v = args.Next();
                if (size == 3) snprintf(buf, sizeof(buf), (spec + "ll" + conv).c_str(), (unsigned long long)v);
                else if (size == 1) snprintf(buf, sizeof(buf), (spec + conv).c_str(), unsigned(uint16_t(v)));
                else snprintf(buf, sizeof(buf), (spec + conv).c_str(), uint32_t(v));
                appendAscii(buf);
                break;
            }
            case 'p':
                snprintf(buf, sizeof(buf), "%08X", uint32_t(args.Next()));
                appendAscii(buf);
                break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            {
                uint64_t bits = args.Next();
                double d;
                memcpy(&d, &bits, 8);
                snprintf(buf, sizeof(buf), (spec + conv).c_str(), d);
                appendAscii(buf);
                break;
            }
            case 'c': case 'C':
            {
                char16_t ch = char16_t(args.Next());
                bool wideChar = (conv == 'C') != wide || size == 2;
                if (!wideChar) ch &= 0xFF;
                std::u16string s(1, ch);
                int width = atoi(spec.c_str() + 1 + strspn(spec.c_str() + 1, "-+ #0"));
                bool left = spec.find('-') != std::string::npos;
                if (!left) while ((int)s.size() < width) s.insert(s.begin(), ' ');
                while ((int)s.size() < width) s += ' ';
                out += s;
                break;
            }
            case 's': case 'S': case 'Z':
            {
                uint32_t p = uint32_t(args.Next());
                bool wideStr = size == 2 ? true : size == 1 ? false : ((conv == 'S') != wide);
                std::u16string s;
                if (!p) s = u"(null)";
                else if (wideStr) s = ReadGuestWString(p, precision >= 0 ? precision : SIZE_MAX);
                else
                {
                    std::string n = ReadGuestString(p, precision >= 0 ? precision : SIZE_MAX);
                    for (unsigned char ch : n) s += char16_t(ch);
                }
                const char* w = spec.c_str() + 1 + strspn(spec.c_str() + 1, "-+ #0");
                int width = atoi(w);
                bool left = spec.find('-') != std::string::npos;
                if (!left) while ((int)s.size() < width) s.insert(s.begin(), ' ');
                while ((int)s.size() < width) s += ' ';
                out += s;
                break;
            }
            case 'n':
                args.Next();
                break;
            default:
                out += '%';
                out += char16_t(conv);
                break;
            }
            (void)longDouble;
        }
        return out;
    }

    std::u16string NarrowFmt(uint32_t p)
    {
        std::u16string s;
        for (unsigned char c : ReadGuestString(p)) s += char16_t(c);
        return s;
    }

    // Writes narrow output; returns length or -1 (truncated, _snprintf semantics).
    int WriteNarrow(uint32_t buf, int64_t count, const std::u16string& s)
    {
        size_t n = s.size();
        if (count >= 0 && n >= size_t(count))
        {
            for (int64_t i = 0; i < count; i++) Store8(buf + uint32_t(i), uint8_t(s[i]));
            return n == size_t(count) ? int(n) : -1;
        }
        for (size_t i = 0; i < n; i++) Store8(buf + uint32_t(i), uint8_t(s[i]));
        Store8(buf + uint32_t(n), 0);
        return int(n);
    }

    int WriteWide(uint32_t buf, int64_t count, const std::u16string& s)
    {
        size_t n = s.size();
        if (count >= 0 && n >= size_t(count))
        {
            for (int64_t i = 0; i < count; i++) Store16(buf + uint32_t(i * 2), s[i]);
            return n == size_t(count) ? int(n) : -1;
        }
        for (size_t i = 0; i < n; i++) Store16(buf + uint32_t(i * 2), s[i]);
        Store16(buf + uint32_t(n * 2), 0);
        return int(n);
    }
}

GUEST_EXPORT(sprintf)
{
    ArgSource a{ &ctx, 2 };
    RETURN(int64_t(WriteNarrow(ARG(0), -1, Format(NarrowFmt(ARG(1)), a, false))));
}

GUEST_EXPORT(_snprintf)
{
    ArgSource a{ &ctx, 3 };
    RETURN(int64_t(WriteNarrow(ARG(0), ARG(1), Format(NarrowFmt(ARG(2)), a, false))));
}

GUEST_EXPORT(_vsnprintf)
{
    ArgSource a{ nullptr, 0, ARG(3) };
    RETURN(int64_t(WriteNarrow(ARG(0), ARG(1), Format(NarrowFmt(ARG(2)), a, false))));
}

GUEST_EXPORT(swprintf)        // old MS form: swprintf(buf, fmt, ...)
{
    ArgSource a{ &ctx, 2 };
    RETURN(int64_t(WriteWide(ARG(0), -1, Format(ReadGuestWString(ARG(1)), a, true))));
}

GUEST_EXPORT(_snwprintf)
{
    ArgSource a{ &ctx, 3 };
    RETURN(int64_t(WriteWide(ARG(0), ARG(1), Format(ReadGuestWString(ARG(2)), a, true))));
}

GUEST_EXPORT(vswprintf)       // old MS form: vswprintf(buf, fmt, va_list)
{
    ArgSource a{ nullptr, 0, ARG(2) };
    RETURN(int64_t(WriteWide(ARG(0), -1, Format(ReadGuestWString(ARG(1)), a, true))));
}

GUEST_EXPORT(_vscwprintf)
{
    ArgSource a{ nullptr, 0, ARG(1) };
    RETURN(int64_t(Format(ReadGuestWString(ARG(0)), a, true).size()));
}

GUEST_EXPORT(DbgPrint)
{
    ArgSource a{ &ctx, 1 };
    std::u16string s = Format(NarrowFmt(ARG(0)), a, false);
    std::string n;
    for (char16_t c : s) n += char(c);
    LOG("[game] %s%s", n.c_str(), (!n.empty() && n.back() == '\n') ? "" : "\n");
    RETURN(0);
}

// ---------------------------------------------------------------------------
// Rtl strings. ANSI_STRING / UNICODE_STRING: u16 Length, u16 MaximumLength, u32 Buffer.
// ---------------------------------------------------------------------------
GUEST_EXPORT(RtlInitAnsiString)
{
    uint32_t dst = ARG(0), src = ARG(1);
    uint16_t len = src ? uint16_t(ReadGuestString(src).size()) : 0;
    Store16(dst + 0, len);
    Store16(dst + 2, src ? len + 1 : 0);
    Store32(dst + 4, src);
    RETURN(0);
}

GUEST_EXPORT(RtlInitUnicodeString)
{
    uint32_t dst = ARG(0), src = ARG(1);
    uint16_t len = src ? uint16_t(ReadGuestWString(src).size() * 2) : 0;
    Store16(dst + 0, len);
    Store16(dst + 2, src ? len + 2 : 0);
    Store32(dst + 4, src);
    RETURN(0);
}

GUEST_EXPORT(RtlFreeAnsiString)
{
    uint32_t s = ARG(0);
    if (uint32_t buf = Load32(s + 4)) Memory::FreeVirtual(buf);
    Store32(s + 4, 0);
    Store16(s, 0);
    Store16(s + 2, 0);
    RETURN(0);
}

GUEST_EXPORT(RtlUnicodeStringToAnsiString)
{
    uint32_t dst = ARG(0), src = ARG(1), alloc = ARG(2);
    uint16_t len = Load16(src) / 2;
    std::u16string w = ReadGuestWString(Load32(src + 4), len);
    uint32_t buf;
    if (alloc)
    {
        buf = Memory::AllocVirtual(uint32_t(w.size() + 1));
        Store16(dst + 2, uint16_t(w.size() + 1));
        Store32(dst + 4, buf);
    }
    else
    {
        buf = Load32(dst + 4);
        if (Load16(dst + 2) < w.size() + 1) RETURN(0x80000005); // STATUS_BUFFER_OVERFLOW
    }
    for (size_t i = 0; i < w.size(); i++) Store8(buf + uint32_t(i), uint8_t(w[i] < 0x100 ? w[i] : '?'));
    Store8(buf + uint32_t(w.size()), 0);
    Store16(dst, uint16_t(w.size()));
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(RtlMultiByteToUnicodeN)
{
    uint32_t uni = ARG(0), maxBytes = ARG(1), pResult = ARG(2), mb = ARG(3), mbSize = ARG(4);
    uint32_t n = (std::min)(maxBytes / 2, mbSize);
    for (uint32_t i = 0; i < n; i++) Store16(uni + i * 2, Load8(mb + i));
    if (pResult) Store32(pResult, n * 2);
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(RtlUnicodeToMultiByteN)
{
    uint32_t mb = ARG(0), maxBytes = ARG(1), pResult = ARG(2), uni = ARG(3), uniSize = ARG(4);
    uint32_t n = (std::min)(maxBytes, uniSize / 2);
    for (uint32_t i = 0; i < n; i++)
    {
        uint16_t c = Load16(uni + i * 2);
        Store8(mb + i, uint8_t(c < 0x100 ? c : '?'));
    }
    if (pResult) Store32(pResult, n);
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(RtlFillMemoryUlong)
{
    uint32_t dst = ARG(0), len = ARG(1), pattern = ARG(2);
    // pattern is a ULONG value; written in guest (big-endian) order
    for (uint32_t i = 0; i + 4 <= len; i += 4) Store32(dst + i, pattern);
    RETURN(0);
}

GUEST_EXPORT(RtlCompareMemoryUlong)
{
    uint32_t src = ARG(0), len = ARG(1), pattern = ARG(2);
    uint32_t i = 0;
    for (; i + 4 <= len; i += 4) if (Load32(src + i) != pattern) break;
    RETURN(i);
}

GUEST_EXPORT(RtlNtStatusToDosError)
{
    using Fn = ULONG(WINAPI*)(LONG);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlNtStatusToDosError");
    RETURN(fn ? fn(LONG(ARG(0))) : (ARG(0) ? 31 : 0));
}

// ---------------------------------------------------------------------------
// XEX / module queries
// ---------------------------------------------------------------------------
GUEST_EXPORT(RtlImageXexHeaderField)
{
    RETURN(Loader::XexHeaderField(ARG(0), ARG(1)));
}

GUEST_EXPORT(XexGetModuleHandle)
{
    std::string name = ReadGuestString(ARG(0));
    uint32_t h = Loader::ModuleHandle(name);
    if (ARG(1)) Store32(ARG(1), h);
    RETURN(h ? STATUS_SUCCESS : 0xC0000135 /*STATUS_DLL_NOT_FOUND*/);
}

GUEST_EXPORT(XexGetModuleSection)
{
    std::string name = ReadGuestString(ARG(1));
    uint32_t addr = 0, size = 0;
    if (!Loader::FindSection(ARG(0), name, addr, size))
    {
        LOG("XexGetModuleSection(%08X, '%s'): not found\n", ARG(0), name.c_str());
        RETURN(STATUS_NOT_FOUND);
    }
    if (ARG(2)) Store32(ARG(2), addr);
    if (ARG(3)) Store32(ARG(3), size);
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(XexGetProcedureAddress)
{
    uint32_t addr = Loader::ProcedureAddress(ARG(0), ARG(1));
    TRACE("XexGetProcedureAddress(%08X, %u) -> %08X\n", ARG(0), ARG(1), addr);
    if (!addr) LOG("XexGetProcedureAddress(module %08X, ordinal %u): not found\n", ARG(0), ARG(1));
    if (ARG(2)) Store32(ARG(2), addr);
    RETURN(addr ? STATUS_SUCCESS : 0xC0000139 /*STATUS_ENTRYPOINT_NOT_FOUND*/);
}

// XexLoadImage(name, flags, minVersion, pHandle): maps a module (Burnout CRASH! loads
// game:\DLL\CRASH.DLL.XEX) and, the first time, calls its entry point with
// DLL_PROCESS_ATTACH as the console loader does.
GUEST_EXPORT(XexLoadImage)
{
    std::string name = ReadGuestString(ARG(0));
    uint32_t pHandle = ARG(3), entry = 0;
    uint32_t handle = Loader::LoadModule(name, entry);
    LOG("XexLoadImage('%s', flags %X) -> %08X\n", name.c_str(), ARG(1), handle);
    if (pHandle) Store32(pHandle, handle);
    if (!handle) RETURN(0xC0000135 /*STATUS_DLL_NOT_FOUND*/);
    if (entry)
    {
        PPCContext saved = ctx;
        ctx.r3.u64 = handle;
        ctx.r4.u64 = 1;     // DLL_PROCESS_ATTACH
        ctx.r5.u64 = 0;
        GuestCall(ctx, entry);
        uint32_t ok = ctx.r3.u32;
        ctx = saved;
        LOG("XexLoadImage: entry %08X returned %u\n", entry, ok);
        if (!ok) RETURN(STATUS_UNSUCCESSFUL);
    }
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(XexUnloadImage)
{
    LOG("XexUnloadImage(%08X): kept loaded\n", ARG(0));
    RETURN(STATUS_SUCCESS);
}

GUEST_EXPORT(XexCheckExecutablePrivilege) { RETURN(0); }

// ---------------------------------------------------------------------------
// DPCs. KDPC: type u16, cpus u8 x2, list entry (8), routine +0xC, context +0x10,
// argument1 +0x14, argument2 +0x18. The console runs a queued DPC soon after, at
// dispatch level; here it runs at once on the queuing thread (the title queues it
// from its graphics interrupt callback).
// ---------------------------------------------------------------------------
GUEST_EXPORT(KeInitializeDpc)
{
    uint32_t dpc = ARG(0);
    memset(GuestPtr<uint8_t>(dpc), 0, 0x1C);
    Store16(dpc + 0, 19);         // DpcObject
    Store32(dpc + 0xC, ARG(1));
    Store32(dpc + 0x10, ARG(2));
    RETURN(0);
}

GUEST_EXPORT(KeInsertQueueDpc)
{
    uint32_t dpc = ARG(0), a1 = ARG(1), a2 = ARG(2);
    uint32_t routine = Load32(dpc + 0xC);
    Store32(dpc + 0x14, a1);
    Store32(dpc + 0x18, a2);
    if (!routine) RETURN(0);
    PPCContext saved = ctx;
    ctx.r3.u64 = dpc;
    ctx.r4.u64 = Load32(dpc + 0x10);
    ctx.r5.u64 = a1;
    ctx.r6.u64 = a2;
    GuestCall(ctx, routine);
    ctx = saved;
    RETURN(1);
}

GUEST_EXPORT(KeRemoveQueueDpc) { RETURN(0); }   // DPCs never stay queued

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
GUEST_EXPORT(ExGetXConfigSetting)
{
    uint32_t category = ARG(0) & 0xFFFF, setting = ARG(1) & 0xFFFF, buf = ARG(2), size = ARG(3), pRequired = ARG(4);
    uint32_t value = 0, valueSize = 4;
    bool known = true;
    if (category == 3)            // XCONFIG_USER_CATEGORY
    {
        switch (setting)
        {
        case 0x0A: value = 0x00010000; break;   // video flags: widescreen
        case 0x09: value = 1; break;            // language: English
        case 0x0E: valueSize = 2; value = 0; break;
        case 0x0B: value = 0x00010000; break;   // audio flags
        default: known = false; break;
        }
    }
    else if (category == 2 && setting == 0x0C) { value = 0x00010000; }   // retail flags
    else known = false;

    if (!known) LOG("ExGetXConfigSetting(%u, %u): returning zero\n", category, setting);
    if (pRequired) Store16(pRequired, uint16_t(valueSize));
    if (buf && size)
    {
        memset(GuestPtr(buf), 0, size);
        if (valueSize == 4 && size >= 4) Store32(buf, value);
        else if (valueSize == 2 && size >= 2) Store16(buf, uint16_t(value));
    }
    RETURN(STATUS_SUCCESS);
}

// ---------------------------------------------------------------------------
// Crypto
// ---------------------------------------------------------------------------
static void DigestBytes(const sha1::SHA1& s, uint8_t out[20])
{
    const uint32_t* w = s.getDigest();
    for (int i = 0; i < 5; i++)
        for (int b = 0; b < 4; b++) out[i * 4 + b] = uint8_t(w[i] >> (24 - 8 * b));
}

GUEST_EXPORT(XeCryptSha)
{
    sha1::SHA1 s;
    for (int i = 0; i < 3; i++)
    {
        uint32_t p = ARG(i * 2), n = ARG(i * 2 + 1);
        if (p && n) s.processBytes(GuestPtr(p), n);
    }
    uint8_t digest[20];
    DigestBytes(s, digest);
    uint32_t out = ARG(6), outSize = ARG(7);
    memcpy(GuestPtr(out), digest, (std::min)(outSize, 20u));
    RETURN(0);
}

GUEST_EXPORT(XeCryptRotSumSha)
{
    // Approximation: plain SHA-1 over both inputs (rotsum not modelled).
    sha1::SHA1 s;
    if (ARG(0) && ARG(1)) s.processBytes(GuestPtr(ARG(0)), ARG(1));
    if (ARG(2) && ARG(3)) s.processBytes(GuestPtr(ARG(2)), ARG(3));
    uint8_t digest[20];
    DigestBytes(s, digest);
    memcpy(GuestPtr(ARG(4)), digest, (std::min)(ARG(5), 20u));
    RETURN(0);
}

GUEST_EXPORT(XeCryptBnQwBeSigVerify) { RETURN(1); }   // signatures always "valid"

GUEST_EXPORT(XeKeysGetKey)
{
    uint32_t buf = ARG(1), pSize = ARG(2);
    if (buf && pSize) memset(GuestPtr(buf), 0, Load32(pSize));
    RETURN(STATUS_SUCCESS);
}

// ---------------------------------------------------------------------------
// Debug / system
// ---------------------------------------------------------------------------
GUEST_EXPORT(KeBugCheck) { Fatal("KeBugCheck(%08X)", ARG(0)); }
GUEST_EXPORT(KeBugCheckEx) { Fatal("KeBugCheckEx(%08X, %08X, %08X, %08X, %08X)", ARG(0), ARG(1), ARG(2), ARG(3), ARG(4)); }
GUEST_EXPORT(DbgBreakPoint) { LOG("DbgBreakPoint at lr=%08X\n", uint32_t(ctx.lr)); RETURN(0); }
GUEST_EXPORT(RtlRaiseException)
{
    uint32_t rec = ARG(0);
    // EXCEPTION_RECORD: code, flags, record, address, numParams, info[]
    if (Load32(rec) == 0x406D1388)
    {
        // MSVC "set thread name" (THREADNAME_INFO: type 0x1000, name, thread id, flags).
        // Only a debugger acts on it; name the host thread when it names the caller.
        uint32_t info = rec + 0x14;
        if (Load32(info) == 0x1000)
        {
            std::string name = ReadGuestString(Load32(info + 4), 64);
            uint32_t id = Load32(info + 8);
            TRACE("thread name '%s' (id %08X)\n", name.c_str(), id);
            if (id == 0xFFFFFFFF)
            {
                std::wstring w(name.begin(), name.end());
                SetThreadDescription(GetCurrentThread(), w.c_str());
            }
        }
        RETURN(0);
    }
    Fatal("RtlRaiseException(code %08X, flags %08X, address %08X)", Load32(rec), Load32(rec + 4), Load32(rec + 0xC));
}
GUEST_EXPORT(RtlUnwind) { Fatal("RtlUnwind called (exceptions are not supported)"); }
GUEST_EXPORT(__C_specific_handler) { RETURN(1); /* ExceptionContinueSearch */ }
GUEST_EXPORT(RtlCaptureContext) { RETURN(0); }

GUEST_EXPORT(HalReturnToFirmware)
{
    LOG("HalReturnToFirmware(%u): exiting\n", ARG(0));
    ExitProcess(0);
}

GUEST_EXPORT(ExRegisterTitleTerminateNotification) { RETURN(0); }
GUEST_EXPORT(KiApcNormalRoutineNop) { RETURN(0); }

// Networking: report a working stack with no connectivity.
GUEST_EXPORT(NetDll_WSAStartup)
{
    if (ARG(2)) { memset(GuestPtr(ARG(2)), 0, 0x190); Store16(ARG(2), 0x0202); Store16(ARG(2) + 2, 0x0202); }
    RETURN(0);
}
GUEST_EXPORT(NetDll_WSACleanup) { RETURN(0); }
GUEST_EXPORT(XNetLogonGetTitleID) { RETURN(0x58410B5D); }

// Networking, continued: the console has no network connection. Winsock events are kernel
// events (the title waits on them from its network thread, so the waits must block); sockets
// cannot be created and every socket call fails with a Winsock error.
namespace
{
    constexpr uint32_t kWsaNetDown = 10050, kWsaNotSock = 10038, kSocketError = 0xFFFFFFFF;
    thread_local uint32_t t_wsaError = 0;
    uint32_t SocketFail(uint32_t error = kWsaNotSock) { t_wsaError = error; return kSocketError; }
}

GUEST_EXPORT(NetDll_WSAGetLastError) { RETURN(t_wsaError); }
GUEST_EXPORT(NetDll_WSASetLastError) { t_wsaError = ARG(0); RETURN(0); }
GUEST_EXPORT(NetDll_WSACreateEvent) { RETURN(Kernel::CreateDispatcherHandle(kNotificationEvent, 0)); }
GUEST_EXPORT(NetDll_WSACloseEvent) { RETURN(Kernel::CloseHandle(ARG(0)) ? 1 : 0); }
GUEST_EXPORT(NetDll_WSASetEvent)
{
    uint32_t o = Kernel::ResolveWaitable(ARG(0));
    if (o) Kernel::SetEvent(o);
    RETURN(o ? 1 : 0);
}
GUEST_EXPORT(NetDll_WSAResetEvent)
{
    uint32_t o = Kernel::ResolveWaitable(ARG(0));
    if (o) Kernel::ResetEvent(o);
    RETURN(o ? 1 : 0);
}
// (count, events, wait all, timeout in ms or ~0, alertable): WSA_WAIT_EVENT_0 + i or WSA_WAIT_TIMEOUT
// (258), the same values as the kernel wait status.
GUEST_EXPORT(NetDll_WSAWaitForMultipleEvents)
{
    uint32_t count = ARG(0), arr = ARG(1), ms = ARG(3);
    uint32_t objs[64];
    if (!count || count > 64) RETURN(SocketFail(87));
    for (uint32_t i = 0; i < count; i++)
        if (!(objs[i] = Kernel::ResolveWaitable(Load32(arr + 4 * i)))) RETURN(SocketFail(6));
    int64_t timeout = -int64_t(ms) * 10000;
    RETURN(Kernel::WaitMultiple(objs, count, ARG(2) != 0, ms == 0xFFFFFFFF ? nullptr : &timeout));
}

GUEST_EXPORT(NetDll_socket) { RETURN(SocketFail(kWsaNetDown)); }
GUEST_EXPORT(NetDll_closesocket) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_shutdown) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_bind) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_listen) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_accept) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_connect) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_select) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_setsockopt) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_getsockopt) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_ioctlsocket) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_getsockname) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_getpeername) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_send) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_sendto) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_recv) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_recvfrom) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSASend) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSASendTo) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSARecv) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSARecvFrom) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSAEventSelect) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll_WSAGetOverlappedResult) { t_wsaError = kWsaNotSock; RETURN(0); }   // FALSE
GUEST_EXPORT(NetDll_WSACancelOverlappedIO) { RETURN(SocketFail()); }
GUEST_EXPORT(NetDll___WSAFDIsSet) { RETURN(0); }
GUEST_EXPORT(NetDll_inet_addr) { RETURN(0xFFFFFFFF); }   // INADDR_NONE

GUEST_EXPORT(NetDll_XNetStartup) { RETURN(0); }
GUEST_EXPORT(NetDll_XNetCleanup) { RETURN(0); }
// (caller, XNADDR*): no address; XNET_GET_XNADDR_NONE.
GUEST_EXPORT(NetDll_XNetGetTitleXnAddr)
{
    if (ARG(1)) memset(GuestPtr(ARG(1)), 0, 36);
    RETURN(1);
}
GUEST_EXPORT(NetDll_XNetGetDebugXnAddr)
{
    if (ARG(1)) memset(GuestPtr(ARG(1)), 0, 36);
    RETURN(1);
}
GUEST_EXPORT(NetDll_XNetGetEthernetLinkStatus) { RETURN(0); }   // no link
GUEST_EXPORT(NetDll_XNetGetConnectStatus) { RETURN(0); }        // idle
GUEST_EXPORT(NetDll_XNetRandom)
{
    uint8_t* p = GuestPtr<uint8_t>(ARG(1));
    for (uint32_t i = 0; i < ARG(2); i++) p[i] = uint8_t(rand());
    RETURN(0);
}
GUEST_EXPORT(NetDll_XNetDnsLookup)
{
    if (ARG(3)) Store32(ARG(3), 0);
    RETURN(kWsaNetDown);
}
GUEST_EXPORT(NetDll_XNetGetOpt) { RETURN(kWsaNetDown); }
GUEST_EXPORT(NetDll_XNetSetOpt) { RETURN(kWsaNetDown); }
// Logon state of the network stack, polled by the title's Live code: nothing to report.
GUEST_EXPORT(NetDll_XnpLogonGetStatus) { RETURN(0); }

// Page protection changes (the title makes code pages writable around a patch): host memory is
// always read/write, so report the previous protection as PAGE_READWRITE and succeed.
GUEST_EXPORT(NtProtectVirtualMemory)
{
    if (ARG(3)) Store32(ARG(3), 4);
    RETURN(STATUS_SUCCESS);
}

// Kinect: no sensor. The status block reads all zero (not connected).
GUEST_EXPORT(XamNuiGetDeviceStatus)
{
    if (ARG(0)) memset(GuestPtr(ARG(0)), 0, 0x18);
    RETURN(0);
}

// XStudio requests (a development telemetry channel): accepted and dropped. The title ignores
// the result except to check for failure.
GUEST_EXPORT(XamXStudioRequest) { RETURN(0); }
