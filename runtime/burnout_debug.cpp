// Burnout CRASH! debugging hooks. These override recompiled guest functions
// (XenonRecomp emits each as a weak symbol) to log what the game is doing.
#include "guest.h"
#include <string>
#include <windows.h>

// sub_8AB69AEC(exception): the EASharp runtime's throw/report path. It records the
// exception and then calls BreakToDebugger (resolved from "EASharpDll.dll" into the
// slot at 8AC26B1C), which never returns on the console. Code after it in its
// callers is unreachable, so stop here with the exception's type name.
// Managed object layout: type pointer at object - 8; a type's word 2 is its name.
extern "C" PPC_FUNC(__imp__sub_8AB69AEC);
PPC_FUNC(sub_8AB69AEC)
{
    uint32_t obj = ctx.r3.u32;
    std::string type = "?";
    if (obj > 0x1000)
    {
        uint32_t t = Load32(obj - 8);
        uint32_t name = t > 0x1000 ? Load32(t + 8) : 0;
        if (name > 0x1000) type = ReadGuestString(name, 128);
    }
    Fatal("managed exception %s (object %08X) thrown, called from lr=%08X: the game breaks to the debugger here",
        type.c_str(), obj, uint32_t(ctx.lr));
}

// sub_826D0260(allocator, size, alignment, ?, ?): the launcher's allocator entry.
// Logs failed allocations (the caller at 821EB25C writes through the result unchecked).
extern "C" PPC_FUNC(__imp__sub_826D0260);
PPC_FUNC(sub_826D0260)
{
    uint32_t a = ctx.r3.u32, size = ctx.r4.u32, align = ctx.r5.u32, lr = uint32_t(ctx.lr);
    uint32_t a6 = ctx.r6.u32, a7 = ctx.r7.u32;
    __imp__sub_826D0260(ctx, base);
    static int fails = 0;
    if (!ctx.r3.u32 && fails++ < 20)
    {
        LOG("alloc FAILED: allocator %08X size %u (0x%X) align %u args %08X %08X lr %08X\n", a, size, size, align, a6, a7, lr);
        if (fails == 1)
            for (uint32_t o = 0; o < 0x100; o += 32)
                LOG("  +%03X: %08X %08X %08X %08X %08X %08X %08X %08X\n", o, Load32(a + o), Load32(a + o + 4), Load32(a + o + 8),
                    Load32(a + o + 12), Load32(a + o + 16), Load32(a + o + 20), Load32(a + o + 24), Load32(a + o + 28));
    }
}

// Calls a guest function and reports non-volatile registers (r1, r13-r31) it
// does not preserve.
[[maybe_unused]] static void CheckPreserved(const char* name, PPCFunc* f, PPCContext& ctx, uint8_t* base)
{
    // The context's registers are not stored in index order.
    PPCRegister* regs[32] = {
        &ctx.r0, &ctx.r1, &ctx.r2, &ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7,
        &ctx.r8, &ctx.r9, &ctx.r10, &ctx.r11, &ctx.r12, &ctx.r13, &ctx.r14, &ctx.r15,
        &ctx.r16, &ctx.r17, &ctx.r18, &ctx.r19, &ctx.r20, &ctx.r21, &ctx.r22, &ctx.r23,
        &ctx.r24, &ctx.r25, &ctx.r26, &ctx.r27, &ctx.r28, &ctx.r29, &ctx.r30, &ctx.r31 };
    uint64_t before[32];
    for (int i = 0; i < 32; i++) before[i] = regs[i]->u64;
    uint32_t lr = uint32_t(ctx.lr);
    f(ctx, base);
    static int reports = 0;
    for (int i = 1; i < 32; i++)
    {
        if (i >= 2 && i < 13) continue;   // volatile
        if (regs[i]->u64 != before[i] && reports < 30)
        {
            reports++;
            LOG("%s (called from %08X) changed r%d: %016llX -> %016llX\n", name, lr, i,
                (unsigned long long)before[i], (unsigned long long)regs[i]->u64);
        }
    }
}

// sub_8A1E4B20: throws System.OverflowException. Log the registers the checked
// arithmetic in its callers uses (r3 = result, r25/r26 = operands, r29/r30 = bounds).
extern "C" PPC_FUNC(__imp__sub_8A1E4B20);
PPC_FUNC(sub_8A1E4B20)
{
    LOG("OverflowException thrown from lr %08X: r3 %016llX r25 %016llX r26 %016llX r27 %016llX r29 %016llX r30 %016llX\n",
        uint32_t(ctx.lr), (unsigned long long)ctx.r3.u64, (unsigned long long)ctx.r25.u64, (unsigned long long)ctx.r26.u64,
        (unsigned long long)ctx.r27.u64, (unsigned long long)ctx.r29.u64, (unsigned long long)ctx.r30.u64);
    __imp__sub_8A1E4B20(ctx, base);
}

