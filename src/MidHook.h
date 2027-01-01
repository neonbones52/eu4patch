#pragma once
// A hook in the middle of a game function: the whole instructions at the site (at least 5 bytes) are replaced by a jump
// to a stub that saves the general-purpose registers, the flags and xmm0-xmm5, calls a C++ handler with the registers,
// restores them (with the handler's changes) and goes on at ctx.rip: by default the copied instructions and then the
// instruction after them, or any address the handler chose.
//
// The caller guarantees what this file cannot see: the copied instructions are position independent (no RIP-relative
// operand, no relative jump or call) and no jump of the game lands inside the replaced bytes after their first one;
// tools/make_sigs.py's site signature pins the bytes, docs/PATCHES.md records the checks (A: the function's assembly).
// The handler must not change rsp. xmm6-xmm15 and the upper halves of the ymm registers are the handler's to keep (the
// compiler keeps xmm6+ for any function; EU4Perf is built without AVX code in handlers).
#include <cstdint>

namespace perf {

struct MidContext {
    uint64_t rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rflags;
    uint64_t rip;   // where execution goes on; set to the copied instructions before the handler runs
};
static_assert(sizeof(MidContext) == 0x90);

using MidHandler = void (*)(MidContext*);

// absolute: the site's address for image base 0x140000000 (game::addr); stolen: the length of the whole instructions
// replaced, 5..16, which must equal the site's bytes `expect` (a last check against a wrong site). Writes the log line.
bool midHook(uint64_t absolute, int stolen, const uint8_t* expect, MidHandler handler, const char* name);
// The same for a site of `mov rcx, reg` (3 bytes) and a call to `callee`, whose distance differs between the builds.
bool midHookCall(uint64_t absolute, const uint8_t (&mov)[3], uint64_t callee, MidHandler handler, const char* name);

} // namespace perf
