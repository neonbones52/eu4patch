#include "MidHook.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "Game.h"
#include "Log.h"

namespace perf {
namespace {

// Stubs live in one executable block within +-2 GB of the game's code (a 5-byte jmp rel32 reaches it).
std::mutex g_mutex;
uint8_t* g_block = nullptr;
size_t g_used = 0;
constexpr size_t kBlock = 0x10000;

uint8_t* allocNear(uintptr_t target) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t lo = target > 0x7FF00000 ? target - 0x7FF00000 : gran;
    const uintptr_t hi = target + 0x7FF00000;
    // downwards from the target first, then upwards
    for (int dir = 0; dir < 2; ++dir) {
        uintptr_t a = (target & ~(gran - 1));
        while (dir == 0 ? a > lo : a < hi) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi)) break;
            const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            if (mbi.State == MEM_FREE) {
                const uintptr_t start = (base + gran - 1) & ~(gran - 1);
                if (start + kBlock <= base + mbi.RegionSize && start >= lo && start + kBlock <= hi)
                    if (void* p = VirtualAlloc(reinterpret_cast<void*>(start), kBlock, MEM_COMMIT | MEM_RESERVE,
                                               PAGE_EXECUTE_READWRITE))
                        return static_cast<uint8_t*>(p);
            }
            if (dir == 0) {
                if (base < gran) break;
                a = base - 1;
                a &= ~(gran - 1);
            } else {
                a = base + mbi.RegionSize;
            }
        }
    }
    return nullptr;
}

struct Emit {
    uint8_t* p;
    void b(std::initializer_list<uint8_t> bytes) {
        for (uint8_t x : bytes) *p++ = x;
    }
    void q(uint64_t v) {
        std::memcpy(p, &v, 8);
        p += 8;
    }
};

// The stub (x64, all in one piece):
//   push rax (the rip slot), pushfq, push r15..r8, rdi, rsi, rbp, a slot for rsp, rbx, rdx, rcx, rax -> MidContext at rsp
//   ctx.rsp = the site's rsp; ctx.rip = the trampoline (the copied instructions)
//   rbx = ctx; align the stack; save xmm0-xmm5; call handler(ctx); restore xmm0-xmm5; rsp = ctx
//   pop the registers back (skipping the rsp slot), popfq, lea rsp, [rsp+8]; jmp [rsp-8] (ctx.rip; no ret, so a CPU
//   with shadow stacks sees no unmatched return)
// trampoline: the copied instructions; jmp [rip+0]; dq site + stolen
size_t emitStub(uint8_t* at, MidHandler handler, const uint8_t* site, int stolen) {
    Emit e{at};
    e.b({0x50, 0x9C});                                       // push rax; pushfq
    e.b({0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54});   // push r15..r12
    e.b({0x41, 0x53, 0x41, 0x52, 0x41, 0x51, 0x41, 0x50});   // push r11..r8
    e.b({0x57, 0x56, 0x55});                                 // push rdi, rsi, rbp
    e.b({0x50});                                             // push rax: the rsp slot
    e.b({0x53, 0x52, 0x51, 0x50});                           // push rbx, rdx, rcx, rax
    e.b({0x48, 0x8D, 0x84, 0x24, 0x90, 0x00, 0x00, 0x00});   // lea rax, [rsp+0x90]
    e.b({0x48, 0x89, 0x44, 0x24, 0x20});                     // mov [rsp+0x20], rax
    uint8_t* trampImm = nullptr;
    e.b({0x48, 0xB8});                                       // mov rax, imm64 (the trampoline)
    trampImm = e.p;
    e.q(0);
    e.b({0x48, 0x89, 0x84, 0x24, 0x88, 0x00, 0x00, 0x00});   // mov [rsp+0x88], rax
    e.b({0x48, 0x89, 0xE3});                                 // mov rbx, rsp
    e.b({0x48, 0x83, 0xE4, 0xF0});                           // and rsp, -16
    e.b({0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00});         // sub rsp, 0x80 (shadow space + xmm0-5)
    for (uint8_t r = 0; r < 6; ++r)                          // movups [rsp+0x20+16r], xmm r
        e.b({0x0F, 0x11, static_cast<uint8_t>(0x44 | (r << 3)), 0x24, static_cast<uint8_t>(0x20 + 16 * r)});
    e.b({0x48, 0x89, 0xD9});                                 // mov rcx, rbx
    e.b({0x48, 0xB8});                                       // mov rax, handler
    e.q(reinterpret_cast<uint64_t>(handler));
    e.b({0xFF, 0xD0});                                       // call rax
    for (uint8_t r = 0; r < 6; ++r)                          // movups xmm r, [rsp+0x20+16r]
        e.b({0x0F, 0x10, static_cast<uint8_t>(0x44 | (r << 3)), 0x24, static_cast<uint8_t>(0x20 + 16 * r)});
    e.b({0x48, 0x89, 0xDC});                                 // mov rsp, rbx
    e.b({0x58, 0x59, 0x5A, 0x5B});                           // pop rax, rcx, rdx, rbx
    e.b({0x48, 0x8D, 0x64, 0x24, 0x08});                     // lea rsp, [rsp+8]: the rsp slot
    e.b({0x5D, 0x5E, 0x5F});                                 // pop rbp, rsi, rdi
    e.b({0x41, 0x58, 0x41, 0x59, 0x41, 0x5A, 0x41, 0x5B});   // pop r8..r11
    e.b({0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F});   // pop r12..r15
    e.b({0x9D});                                             // popfq
    e.b({0x48, 0x8D, 0x64, 0x24, 0x08});                     // lea rsp, [rsp+8]: the rip slot
    e.b({0xFF, 0x64, 0x24, 0xF8});                           // jmp [rsp-8]
    // trampoline
    const uint64_t tramp = reinterpret_cast<uint64_t>(e.p);
    std::memcpy(trampImm, &tramp, 8);
    std::memcpy(e.p, site, static_cast<size_t>(stolen));
    e.p += stolen;
    e.b({0xFF, 0x25, 0x00, 0x00, 0x00, 0x00});               // jmp [rip+0]
    e.q(reinterpret_cast<uint64_t>(site) + static_cast<uint64_t>(stolen));
    return static_cast<size_t>(e.p - at);
}

} // namespace

bool midHook(uint64_t absolute, int stolen, const uint8_t* expect, MidHandler handler, const char* name) {
    if (!absolute || stolen < 5 || stolen > 16) {
        logf("midhook %s: no address", name);
        return false;
    }
    auto* site = static_cast<uint8_t*>(game::rva(absolute));
    if (std::memcmp(site, expect, static_cast<size_t>(stolen)) != 0) {
        logf("midhook %s at %p: the bytes there are not the expected ones (hooked by something else?)", name, site);
        return false;
    }
    std::lock_guard lock(g_mutex);
    if (!g_block) {
        g_block = allocNear(reinterpret_cast<uintptr_t>(site));
        if (!g_block) {
            logf("midhook %s: no memory within 2 GB of the game's code", name);
            return false;
        }
    }
    if (g_used + 512 > kBlock) {
        logf("midhook %s: the stub block is full", name);
        return false;
    }
    uint8_t* stub = g_block + g_used;
    const int64_t reach = reinterpret_cast<intptr_t>(stub) - reinterpret_cast<intptr_t>(site + 5);
    if (reach != static_cast<int32_t>(reach)) {
        logf("midhook %s: the stub is out of a jump's reach", name);
        return false;
    }
    g_used += (emitStub(stub, handler, site, stolen) + 15) & ~size_t(15);
    FlushInstructionCache(GetCurrentProcess(), stub, 512);
    // jmp rel32 to the stub, the rest of the replaced bytes int3 (nothing jumps there)
    uint8_t patch[16];
    patch[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(stub) - reinterpret_cast<intptr_t>(site + 5));
    std::memcpy(patch + 1, &rel, 4);
    for (int i = 5; i < stolen; ++i) patch[i] = 0xCC;
    DWORD old = 0;
    if (!VirtualProtect(site, static_cast<SIZE_T>(stolen), PAGE_EXECUTE_READWRITE, &old)) {
        logf("midhook %s: VirtualProtect failed", name);
        return false;
    }
    std::memcpy(site, patch, static_cast<size_t>(stolen));
    VirtualProtect(site, static_cast<SIZE_T>(stolen), old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, static_cast<SIZE_T>(stolen));
    logf("midhook %s at %p (stub %p)", name, site, stub);
    return true;
}

bool midHookCall(uint64_t absolute, const uint8_t (&mov)[3], uint64_t callee, MidHandler handler, const char* name) {
    uint8_t expect[8] = {mov[0], mov[1], mov[2], 0xE8};
    const auto distance = static_cast<int32_t>(static_cast<int64_t>(callee - (absolute + 8)));
    std::memcpy(expect + 4, &distance, 4);
    return midHook(absolute, 8, expect, handler, name);
}

} // namespace perf
