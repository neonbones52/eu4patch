// Finds the build-dependent addresses and field offsets of Game.h by byte signatures, so one DLL fits every build of
// eu4.exe 1.37.5. The stores' builds differ a little (GOG is a later fix branch; store-specific code shifts a few
// functions and two idler fields). Each signature is a run of whole instructions from the GOG build with the bytes that
// depend on where code and data sit masked out (call/jump targets, RIP-relative and image-base-relative
// displacements), and those that depend on the stack frame's size (sub/add rsp, the frame pointer's place,
// [rsp+x]/[rbp+x] offsets); tools/make_sigs.py makes them and checks that each fits both the GOG and the Steam build.
//
// Safety: a signature must match exactly once in .text, a call site must call the function it is expected to call,
// and on the GOG and Steam builds every result must equal the value checked there. Anything else and nothing is
// resolved: the patches stay out and the game runs as vanilla. GOG-only entries (debugging, patches not carried over
// to Steam yet) are looked for on the GOG build only and are 0 elsewhere; a patch that needs one checks it.
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

#include "Game.h"
#include "Log.h"
#include "measure/Counters.h"

namespace perf::game {
namespace {

enum class Kind {
    Func,   // the match is the function's start (plus off)
    Ret,    // match + off is the return address of a call; the call must target *callee
    Rip,    // RIP-relative operand: target = match + end + int32 at match + off
    Rva,    // [image base + index * scale + disp]: target = image base + int32 at match + off
    Call,   // a call to the function: target = match + end + rel32 at match + off
    Disp,   // a field offset: the 32-bit displacement at match + off
    Site,   // an instruction inside a function (a mid-function hook, MidHook.cpp): match + off
};

struct Entry {
    const char* name;
    Kind kind;
    const char* pattern;   // "48 8B ?? ..."
    int off, end;
    uint64_t gog;          // the value in the GOG build
    uint64_t steam;        // the value in the Steam build
    uint64_t* out;
    const uint64_t* callee;
    bool gogOnly;          // looked for on the GOG build only, 0 elsewhere: only the patches that need it stay off
};

using namespace addr;
const Entry kTable[] = {
#include "SigTable.inc"
};

struct Text {
    const uint8_t* begin = nullptr;
    size_t size = 0;
};

Text findText() {
    const auto exe = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        if (std::memcmp(sec->Name, ".text", 6) == 0) return {exe + sec->VirtualAddress, sec->Misc.VirtualSize};
    return {};
}

std::vector<int> parse(const char* p) {   // -1 = any byte
    std::vector<int> out;
    while (*p) {
        if (*p == ' ') {
            ++p;
        } else if (p[0] == '?') {
            out.push_back(-1);
            p += 2;
        } else {
            auto hex = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
            out.push_back(hex(p[0]) * 16 + hex(p[1]));
            p += 2;
        }
    }
    return out;
}

// Number of matches (0, 1, or 2 meaning "more than one"); *at = the first. Searches for the longest fixed run of the
// pattern with Boyer-Moore-Horspool, then checks the whole pattern around each hit.
int find(const Text& t, const std::vector<int>& pat, const uint8_t** at) {
    size_t runStart = 0, runLen = 0;
    for (size_t i = 0; i < pat.size();) {
        if (pat[i] < 0) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < pat.size() && pat[j] >= 0) ++j;
        if (j - i > runLen) runStart = i, runLen = j - i;
        i = j;
    }
    std::vector<uint8_t> anchor(runLen);
    for (size_t i = 0; i < runLen; ++i) anchor[i] = static_cast<uint8_t>(pat[runStart + i]);
    const std::boyer_moore_horspool_searcher searcher(anchor.begin(), anchor.end());

    int n = 0;
    const uint8_t* end = t.begin + t.size;
    for (const uint8_t* it = t.begin;;) {
        const uint8_t* hit = std::search(it, end, searcher);
        if (hit == end) break;
        it = hit + 1;
        if (hit < t.begin + runStart || hit - runStart + pat.size() > end) continue;
        const uint8_t* s = hit - runStart;
        bool ok = true;
        for (size_t i = 0; i < pat.size() && ok; ++i) ok = pat[i] < 0 || s[i] == pat[i];
        if (!ok) continue;
        if (n++ == 0) *at = s;
        if (n == 2) break;
    }
    return n;
}

uint64_t absolute(const uint8_t* p) { return kImageBase + static_cast<uint64_t>(p - reinterpret_cast<const uint8_t*>(base())); }

int32_t readI32(const uint8_t* p) {
    int32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

} // namespace

bool resolveAddresses(bool logFailures) {
    const int64_t t0 = measure::now();
    const Text text = findText();
    if (!text.begin) {
        if (logFailures) logf("signatures: eu4.exe has no .text section");
        return false;
    }
    const Build build = knownBuild();
    int bad = 0, skipped = 0;
    std::vector<uint64_t> found(std::size(kTable));
    for (size_t k = 0; k < std::size(kTable); ++k) {
        const Entry& e = kTable[k];
        if (e.gogOnly && build != Build::Gog) {
            ++skipped;
            continue;
        }
        const uint8_t* m = nullptr;
        const int n = find(text, parse(e.pattern), &m);
        if (n != 1) {
            if (logFailures) logf("signature %s: %s", e.name, n ? "matches more than once" : "not found");
            ++bad;
            continue;
        }
        uint64_t v = 0;
        switch (e.kind) {
        case Kind::Func:
        case Kind::Ret:
        case Kind::Site: v = absolute(m + e.off); break;
        case Kind::Rip:
        case Kind::Call: v = absolute(m + e.end) + static_cast<int64_t>(readI32(m + e.off)); break;
        case Kind::Rva: v = kImageBase + static_cast<uint32_t>(readI32(m + e.off)); break;
        case Kind::Disp: v = static_cast<uint32_t>(readI32(m + e.off)); break;
        }
        // A global must lie inside the image, a called function in its code, a field offset inside a plausible object.
        const bool sane = e.kind == Kind::Rip || e.kind == Kind::Rva ? v >= kImageBase && v < kImageBase + imageSize()
                          : e.kind == Kind::Call ? v >= absolute(text.begin) && v < absolute(text.begin + text.size)
                          : e.kind == Kind::Disp ? v > 0 && v < 0x10000
                                                 : true;
        if (!sane) {
            if (logFailures) logf("signature %s: 0x%llX is out of range", e.name, static_cast<unsigned long long>(v));
            ++bad;
            continue;
        }
        found[k] = v;
    }
    // Call sites: the call before the return address must go to the function found for it.
    for (size_t k = 0; k < std::size(kTable); ++k) {
        const Entry& e = kTable[k];
        if (e.kind != Kind::Ret || !found[k]) continue;
        const auto calleeIt = std::find_if(std::begin(kTable), std::end(kTable),
                                           [&](const Entry& c) { return c.out == e.callee; });
        const uint64_t callee = calleeIt != std::end(kTable) ? found[calleeIt - std::begin(kTable)] : 0;
        const auto* ret = static_cast<const uint8_t*>(rva(found[k]));
        if (ret[-5] != 0xE8 || !callee || found[k] + static_cast<int64_t>(readI32(ret - 4)) != callee) {
            if (logFailures) logf("signature %s: the call there does not go to the expected function", e.name);
            ++bad;
        }
    }
    // On the builds they were made and checked against, the signatures must give exactly the values checked there.
    if (build != Build::Other)
        for (size_t k = 0; k < std::size(kTable); ++k) {
            if (kTable[k].gogOnly && build != Build::Gog) continue;
            const uint64_t want = build == Build::Gog ? kTable[k].gog : kTable[k].steam;
            if (found[k] && found[k] != want) {
                if (logFailures)
                    logf("signature %s: 0x%llX, the %s build has 0x%llX", kTable[k].name,
                         static_cast<unsigned long long>(found[k]), buildName(build),
                         static_cast<unsigned long long>(want));
                ++bad;
            }
        }
    const double ms = (measure::now() - t0) * measure::msPerTick();
    if (bad) {
        if (logFailures) logf("signatures: %d of %zu did not fit (%.0f ms)", bad, std::size(kTable), ms);
        return false;
    }
    for (size_t k = 0; k < std::size(kTable); ++k) *kTable[k].out = found[k];
    const size_t searched = std::size(kTable) - static_cast<size_t>(skipped);
    if (build != Build::Other)
        logf("signatures: all %zu found (%.0f ms), equal to the %s build's values%s", searched, ms, buildName(build),
             skipped ? " (GOG-only ones not looked for)" : "");
    else
        logf("signatures: all %zu found (%.0f ms; %d GOG-only not looked for); idler fields at 0x%llX, 0x%llX", searched,
             ms, skipped, static_cast<unsigned long long>(addr::Idler_pGameSpeed),
             static_cast<unsigned long long>(addr::Idler_pApplication));
    return true;
}

} // namespace perf::game
