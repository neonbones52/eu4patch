// saves (serialisation part): CWriter::WriteUniformWithSpace<CArray<short>> without the text round trip, in a binary
// save. docs/PATCHES.md.
//
// The game writes every element of such an array as sprintf("%d") into a CToken of type 0xC, then CWriter::Write, which
// in a binary file writes the token type (2 bytes) and atoi of the text (4 bytes) through the file's vtable (A: its
// assembly, 0x1416F28AC), each with its own virtual call. That is ~27% of serialising the gamestate (hs_save:
// CCountry::WriteMembers' call). The patch writes the same 6 bytes per element - 0C 00 and the value as a 32-bit int,
// which is what atoi(sprintf("%d", short)) gives - in one write, and calls the game's own helpers for the label, the
// list and the new line, as the game does. Left to the game: a text file, an empty array (the game writes nothing), and
// should token 0xC fall in CLexer's lookup range (then Write would write it as a string; it does not in 1.37.5).
//
// Fixed-point values go the same way: CWriter::Write(const CFixedPoint*) (217 call sites) prints value/1000 and the
// remainder as "%d.%03d" (or "-0.%03d" for -1 < x < 0) into a CToken of type 0xD, and CWriter::Write parses it back with
// StringToFixedPoint and writes 0D 00 and the 32-bit result (A: 0x140246B90, 0x1416F28CC). The parse gives back the
// value for every int32 (B: StringToFixedPoint - the integer part, exactly three fraction digits, the sign carried for
// "-0.xxx"), so the patch writes 0D 00 and the value in one write. ~13% of the game's serialisation (hs_save).
//
// saves_verify=1: every call also runs the game's function on a copy of the writer into a scratch CMemoryFile and
// compares its bytes with the patch's.
#include <windows.h>

#include <functional>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using game::field;

using WriteShortsFn = void (*)(void* writer, int label, void* array);
using WriterFn = void (*)(void*);
using LabelFn = void (*)(void*, int);
using CtorFn = void* (*)(void*, uint8_t*, int, void*, int, int, bool, bool);

WriteShortsFn g_orig = nullptr;
LabelFn g_label = nullptr;
WriterFn g_startList = nullptr, g_indent = nullptr, g_newLine = nullptr, g_endList = nullptr, g_dtor = nullptr;
CtorFn g_ctor = nullptr;
const int* g_nBase = nullptr;
const int* g_nUsed = nullptr;
bool g_verify = false;

std::atomic<uint64_t> g_calls{0}, g_elems{0}, g_mismatch{0}, g_checked{0};

constexpr int kTokenInt = 0xC;   // CLexer token of an integer (A: the sprintf callers)

void fileWrite(void* f, const void* src, int64_t len) {
    auto vt = *reinterpret_cast<void***>(f);
    reinterpret_cast<void (*)(void*, const void*, int64_t)>(vt[0x50 / 8])(f, src, len);
}
int fileLength(void* f) {
    auto vt = *reinterpret_cast<void***>(f);
    return reinterpret_cast<int (*)(void*)>(vt[addr::FileVt_Length / 8])(f);
}

// What the game writes for the array, with the element tokens in one write.
void writeFast(void* w, int label, const int16_t* first, const int16_t* last) {
    g_label(w, label);
    g_startList(w);
    g_indent(w);
    const size_t n = static_cast<size_t>(last - first);
    thread_local std::vector<uint8_t> buf;
    buf.resize(n * 6);
    uint8_t* p = buf.data();
    for (const int16_t* e = first; e != last; ++e, p += 6) {
        p[0] = kTokenInt;
        p[1] = 0;
        const int32_t v = *e;
        memcpy(p + 2, &v, 4);
    }
    fileWrite(field<void*>(w, addr::Writer_pFile), buf.data(), static_cast<int64_t>(buf.size()));
    g_newLine(w);
    g_endList(w);
}

// The bytes a writer like w writes when `write` runs on a copy of it, into a scratch memory file of `room` bytes.
std::vector<uint8_t> captureWith(void* w, size_t room, const std::function<void(void*)>& write) {
    alignas(16) uint8_t writer[addr::kWriterSize];
    memcpy(writer, w, sizeof writer);
    alignas(16) uint8_t file[0x100] = {};   // CMemoryFile is 0x60 bytes (CGameStateSaveTask's stack)
    void* blob[3] = {};                     // CBlob: overflow past the buffer; stays empty, the buffer is big enough
    std::vector<uint8_t> buf(room);
    g_ctor(file, buf.data(), static_cast<int>(buf.size()), blob, 0 /*BINARY_FILE*/, 1 /*OPEN_WRITE*/, false, false);
    field<void*>(writer, addr::Writer_pFile) = file;
    write(writer);
    const int len = fileLength(file);
    g_dtor(file);
    if (blob[0] || len < 0 || static_cast<size_t>(len) > buf.size()) return {0xFF};   // cannot happen: a mismatch
    buf.resize(static_cast<size_t>(len));
    return buf;
}

void hkWriteShorts(void* w, int label, void* array) {
    auto* a = static_cast<int16_t* const*>(array);   // CArray<short> = std::vector<short>: first, last, end
    const int16_t* first = a ? a[0] : nullptr;
    const int16_t* last = a ? a[1] : nullptr;
    const bool lookup = *g_nBase < kTokenInt && kTokenInt < *g_nUsed;
    if (!w || !field<bool>(w, addr::Writer_bBinary) || first == last || lookup) return g_orig(w, label, array);
    const size_t n = static_cast<size_t>(last - first);
    if (g_verify) {
        const std::vector<uint8_t> game = captureWith(w, n * 6 + 4096, [&](void* c) { g_orig(c, label, array); });
        const std::vector<uint8_t> mine =
            captureWith(w, n * 6 + 4096, [&](void* c) { writeFast(c, label, first, last); });
        g_checked.fetch_add(1, std::memory_order_relaxed);
        if (game != mine && g_mismatch.fetch_add(1) < 16)
            logf("saves: short array of %zu elements DIFFERS (%zu bytes, the game's %zu)", n, mine.size(), game.size());
    }
    writeFast(w, label, first, last);
    g_calls.fetch_add(1, std::memory_order_relaxed);
    g_elems.fetch_add(n, std::memory_order_relaxed);
}

constexpr int kTokenFixed = 0xD;   // CLexer token of a fixed-point value (A: CWriter::Write(const CFixedPoint*))

void (*g_origFixed)(void*, const int32_t*) = nullptr;
std::atomic<uint64_t> g_fixed{0}, g_fixedChecked{0};

void writeFixedFast(void* w, int32_t v) {
    uint8_t b[6] = {kTokenFixed, 0};
    memcpy(b + 2, &v, 4);
    fileWrite(field<void*>(w, addr::Writer_pFile), b, 6);
}

// void CWriter::Write(const CFixedPoint*)
void hkWriteFixed(void* w, const int32_t* value) {
    const bool lookup = *g_nBase < kTokenFixed && kTokenFixed < *g_nUsed;
    if (!w || !value || !field<bool>(w, addr::Writer_bBinary) || lookup) return g_origFixed(w, value);
    const int32_t v = *value;
    if (g_verify) {
        const std::vector<uint8_t> game = captureWith(w, 4096, [&](void* c) { g_origFixed(c, &v); });
        const std::vector<uint8_t> mine = captureWith(w, 4096, [&](void* c) { writeFixedFast(c, v); });
        g_fixedChecked.fetch_add(1, std::memory_order_relaxed);
        if (game != mine && g_mismatch.fetch_add(1) < 16)
            logf("saves: fixed-point value %d DIFFERS (%zu bytes, the game's %zu)", v, mine.size(), game.size());
    }
    writeFixedFast(w, v);
    g_fixed.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

bool installSaveWriter(bool verify) {
    g_verify = verify;
    g_label = reinterpret_cast<LabelFn>(game::rva(addr::Writer_WriteLabel));
    g_startList = reinterpret_cast<WriterFn>(game::rva(addr::Writer_WriteStartList));
    g_indent = reinterpret_cast<WriterFn>(game::rva(addr::Writer_WriteIndent));
    g_newLine = reinterpret_cast<WriterFn>(game::rva(addr::Writer_WriteNewLine));
    g_endList = reinterpret_cast<WriterFn>(game::rva(addr::Writer_WriteEndList));
    g_ctor = reinterpret_cast<CtorFn>(game::rva(addr::MemoryFile_Ctor));
    g_dtor = reinterpret_cast<WriterFn>(game::rva(addr::MemoryFile_Dtor));
    g_nBase = static_cast<const int*>(game::rva(addr::Lexer_nBase));
    g_nUsed = static_cast<const int*>(game::rva(addr::Lexer_nUsedLookup));
    bool ok = hook(addr::Writer_WriteUniformShorts, &hkWriteShorts, &g_orig,
                   "CWriter::WriteUniformWithSpace<CArray<short>>");
    ok &= hook(addr::Writer_WriteFixed, &hkWriteFixed, &g_origFixed, "CWriter::Write(const CFixedPoint*)");
    return ok;
}

void takeSaveWriterStats(uint64_t& calls, uint64_t& elems, uint64_t& fixed, uint64_t& checked, uint64_t& mismatch) {
    calls = g_calls.exchange(0);
    elems = g_elems.exchange(0);
    fixed = g_fixed.exchange(0);
    checked = g_checked.exchange(0) + g_fixedChecked.exchange(0);
    mismatch = g_mismatch.load();
}

} // namespace perf::patches
