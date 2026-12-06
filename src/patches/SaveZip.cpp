// saves (save_zip part): a save's zip entries compressed in parallel by zlib-ng; save loading inflated by libdeflate.
// docs/saves.md.
//
// Compression. CZipArchive::WriteDeflateCompressed(this, src, scratch, scratchSize, crc*, level) reads the whole src
// file from its start (seek/read through src's vtable), deflates it raw (zlib 1.2.3, windowBits -15) at the given
// level - 3 for saves - in scratch-sized pieces, writes the compressed bytes to the archive's own file (this->_pFile,
// +0x00) through its vtable, updates *crc as the CRC-32 of src (the caller starts it at 0xFFFFFFFF, the function
// inverts it at the end) and returns the number of compressed bytes, 0 on failure (A: its assembly). The patch does the
// same with the src cut into 1 MiB chunks deflated on worker threads, pigz style: each chunk primed with the 32 KiB
// before it as the dictionary and ended with a sync flush (the last one finishes the stream), so the chunks' outputs
// put one after another are one valid raw deflate stream of src. The CRC-32 is libdeflate's. The compressed bytes
// differ from the game's (another deflate implementation and chunking); what they inflate to is the same - the user's
// decision, 2026-12-06: acceptable with the checks below. saves_verify=1: the game's own function writes the archive
// (the save stays the game's) and the patch's stream is made too, inflated by libdeflate and compared with src, its
// CRC with the game's. The idea of a parallel deflate of the save is EU4 Performance Accelerator's (nsYW,
// Hook_DeflateStream); this code is EU4Perf's.
//
// Inflation (loading). CZipArchive::ExtractFile(this, out, name) finds the entry by name in the central directory,
// seeks the archive to its local header, reads it (30 bytes, then the name and the extra field) and checks it against
// the central record (version, flags, method, time, date, name length; CRC and sizes unless flag bit 3), then inflates
// it with zlib 1.2.3 in scratch-sized pieces, CRC-32 byte by byte, writing to out through its vtable, and fails on a CRC
// mismatch (B: decompilation; layout A). Loading a save goes through it for each entry ("Continue": gamestate in a TBB
// task under NGameSetup::LoadFile). The patch does the same reads and checks for a deflated entry without a data
// descriptor and of at least 64 KiB, inflates it with libdeflate in one call, checks its CRC-32 and writes it to out in
// one write; anything else, or any failure before out is written, is left to the game's function (which seeks to the
// entry again itself). Deflate output is defined by the input: the bytes are the game's. saves_verify=1: the game's
// function also extracts the entry into a scratch CMemoryFile and the two are compared.
#include <windows.h>

#include <libdeflate.h>
#include <zlib-ng.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

// CFile vtable slots (A: WriteDeflateCompressed, ExtractFile)
void fileSeek(void* f, int pos) {
    auto vt = *reinterpret_cast<void***>(f);
    reinterpret_cast<void (*)(void*, int)>(vt[0x60 / 8])(f, pos);
}
bool fileRead(void* f, void* dst, int len) {
    auto vt = *reinterpret_cast<void***>(f);
    return reinterpret_cast<bool (*)(void*, void*, int)>(vt[0x20 / 8])(f, dst, len);
}
void fileWrite(void* f, const void* src, int64_t len) {
    auto vt = *reinterpret_cast<void***>(f);
    reinterpret_cast<void (*)(void*, const void*, int64_t)>(vt[0x50 / 8])(f, src, len);
}
int fileLength(void* f) {
    auto vt = *reinterpret_cast<void***>(f);
    return reinterpret_cast<int (*)(void*)>(vt[0x88 / 8])(f);
}

constexpr size_t kChunk = 1u << 20;
constexpr size_t kDict = 32u << 10;
constexpr int kMaxInput = 1 << 30;

int workerCount() {
    const unsigned n = std::thread::hardware_concurrency();
    return n < 2 ? 1 : (n > 16 ? 16 : static_cast<int>(n));
}

struct Chunk {
    const uint8_t* src = nullptr;
    size_t len = 0;
    bool last = false;
    bool ok = false;
    std::vector<uint8_t> out;
};

bool deflateChunk(Chunk& c, const uint8_t* begin, int level) {
    zng_stream zs{};
    if (zng_deflateInit2(&zs, level, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    bool ok = true;
    if (c.src > begin) {
        const size_t d = std::min<size_t>(kDict, static_cast<size_t>(c.src - begin));
        ok = zng_deflateSetDictionary(&zs, c.src - d, static_cast<uint32_t>(d)) == Z_OK;
    }
    if (ok) {
        c.out.resize(zng_deflateBound(&zs, static_cast<unsigned long>(c.len)) + 64);
        zs.next_in = c.src;
        zs.avail_in = static_cast<uint32_t>(c.len);
        size_t done = 0;
        for (;;) {
            zs.next_out = c.out.data() + done;
            zs.avail_out = static_cast<uint32_t>(c.out.size() - done);
            const int rc = zng_deflate(&zs, c.last ? Z_FINISH : Z_SYNC_FLUSH);
            done = c.out.size() - zs.avail_out;
            if (c.last ? rc == Z_STREAM_END : (rc == Z_OK && zs.avail_out > 0 && zs.avail_in == 0)) break;
            if (rc != Z_OK && rc != Z_BUF_ERROR) {
                ok = false;
                break;
            }
            c.out.resize(c.out.size() * 2);   // not expected: the bound is enough
        }
        c.out.resize(done);
    }
    zng_deflateEnd(&zs);
    c.ok = ok;
    return ok;
}

// Deflates src into chunks (in order) on worker threads; crc = libdeflate's CRC-32 continuing from `crcIn`.
bool parallelDeflate(const uint8_t* src, size_t len, int level, std::vector<Chunk>& chunks) {
    const size_t n = (len + kChunk - 1) / kChunk;
    chunks.assign(n ? n : 1, Chunk{});
    for (size_t i = 0; i < chunks.size(); ++i) {
        chunks[i].src = src + i * kChunk;
        chunks[i].len = std::min(kChunk, len - std::min(len, i * kChunk));
        chunks[i].last = i + 1 == chunks.size();
    }
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < chunks.size();)
            deflateChunk(chunks[i], src, level);
    };
    std::vector<std::thread> threads;
    const int extra = std::min<int>(workerCount() - 1, static_cast<int>(chunks.size()) - 1);
    for (int i = 0; i < extra; ++i) threads.emplace_back(work);
    work();
    for (auto& t : threads) t.join();
    for (const Chunk& c : chunks)
        if (!c.ok) return false;
    return true;
}

thread_local std::vector<uint8_t> t_src;

int (*g_deflate)(void*, void*, uint8_t*, uint64_t, uint32_t*, int) = nullptr;
bool g_verify = false;
std::atomic<uint64_t> g_fallbacks{0}, g_mismatch{0};

int64_t qpc() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double msPerTick() {
    static const double k = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return 1000.0 / static_cast<double>(f.QuadPart);
    }();
    return k;
}

// saves_verify: the patch's stream inflates to src and its CRC equals the game's.
void verifyStream(const std::vector<Chunk>& chunks, const uint8_t* src, size_t len, uint32_t myCrc, uint32_t gameCrc) {
    std::vector<uint8_t> packed;
    for (const Chunk& c : chunks) packed.insert(packed.end(), c.out.begin(), c.out.end());
    std::vector<uint8_t> back(len);
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    size_t out = 0;
    const bool ok = d && libdeflate_deflate_decompress(d, packed.data(), packed.size(), back.data(), len, &out) ==
                             LIBDEFLATE_SUCCESS &&
                    out == len && memcmp(back.data(), src, len) == 0 && myCrc == gameCrc;
    if (d) libdeflate_free_decompressor(d);
    if (!ok && g_mismatch.fetch_add(1) < 16)
        logf("saves: zip entry of %zu bytes DIFFERS (inflated %zu, crc %08X, the game's %08X)", len, out, myCrc,
             gameCrc);
}

// A line per big entry (the gamestate: one per save), with what the serialisation part did since the last one.
void logEntry(int len, size_t total, int64_t ticks, size_t nChunks, bool verified) {
    uint64_t calls = 0, elems = 0, fixed = 0, checked = 0, mismatch = 0;
    takeSaveWriterStats(calls, elems, fixed, checked, mismatch);
    logf("saves: zip entry %.1f -> %.1f MB in %.0f ms (zlib-ng, %zu chunks%s; %llu differ, %llu left to the game's); "
         "short arrays: %llu (%llu elements), fixed-point values: %llu written directly%s, %llu differ",
         len / 1048576.0, total / 1048576.0, ticks * msPerTick(), nChunks,
         verified ? ", the game's own written, the patch's checked" : "", static_cast<unsigned long long>(g_mismatch.load()),
         static_cast<unsigned long long>(g_fallbacks.load()),
         static_cast<unsigned long long>(calls), static_cast<unsigned long long>(elems),
         static_cast<unsigned long long>(fixed),
         checked ? " and checked against the game's" : "", static_cast<unsigned long long>(mismatch));
}

// int CZipArchive::WriteDeflateCompressed(this, CFile* src, uchar* scratch, uint64 scratchSize, uint* crc, level)
int hkDeflate(void* zip, void* src, uint8_t* scratch, uint64_t scratchSize, uint32_t* crc, int level) {
    void* out = zip ? *reinterpret_cast<void**>(zip) : nullptr;
    const int len = src ? fileLength(src) : 0;
    if (!out || !crc || level < 1 || level > 9 || len <= 0 || len > kMaxInput)
        return g_deflate(zip, src, scratch, scratchSize, crc, level);
    const int64_t t0 = qpc();
    std::vector<uint8_t>& buf = t_src;
    buf.resize(static_cast<size_t>(len));
    fileSeek(src, 0);
    for (int got = 0; got < len;) {   // as the game reads it: from the start, at most 64 MB at a time
        const int n = std::min(len - got, 64 << 20);
        fileRead(src, buf.data() + got, n);
        got += n;
    }
    std::vector<Chunk> chunks;
    const bool ok = parallelDeflate(buf.data(), buf.size(), level, chunks);
    const uint32_t myCrc = ~static_cast<uint32_t>(libdeflate_crc32(~*crc, buf.data(), buf.size()));
    if (!ok) {
        g_fallbacks.fetch_add(1);
        fileSeek(src, 0);
        return g_deflate(zip, src, scratch, scratchSize, crc, level);
    }
    size_t total = 0;
    for (const Chunk& c : chunks) total += c.out.size();
    if (total > 0x7FFFFFFFu) {
        g_fallbacks.fetch_add(1);
        fileSeek(src, 0);
        return g_deflate(zip, src, scratch, scratchSize, crc, level);
    }
    if (g_verify) {   // the game's function writes the archive; the patch's stream is only checked
        fileSeek(src, 0);
        const int r = g_deflate(zip, src, scratch, scratchSize, crc, level);
        verifyStream(chunks, buf.data(), buf.size(), ~myCrc, *crc);   // the game inverts *crc at its end, as above
        if (len >= (1 << 20)) logEntry(len, total, qpc() - t0, chunks.size(), true);
        return r;
    }
    for (const Chunk& c : chunks)
        if (!c.out.empty()) fileWrite(out, c.out.data(), static_cast<int64_t>(c.out.size()));
    *crc = ~myCrc;   // the game ends with NOT *crc: *crc becomes the CRC-32 (see libdeflate_crc32 above)
    const int64_t dt = qpc() - t0;
    if (len >= (1 << 20)) logEntry(len, total, dt, chunks.size(), false);
    if (buf.capacity() > (64u << 20)) std::vector<uint8_t>().swap(buf);
    return static_cast<int>(total);
}

// --- Inflation ---------------------------------------------------------------------------------------------------

template <class T>
T rd(const void* p, uint32_t off) {
    T v;
    memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
    return v;
}

const char* cstr(const void* msvcString) {   // std::string: SSO buffer, or a pointer when capacity (+0x18) >= 16
    return rd<uint64_t>(msvcString, 0x18) >= 16 ? rd<const char*>(msvcString, 0) : static_cast<const char*>(msvcString);
}

bool (*g_extract)(void*, void*, void*) = nullptr;
std::atomic<uint64_t> g_inFallbacks{0}, g_inMismatch{0};

using CtorFn = void* (*)(void*, uint8_t*, int, void*, int, int, bool, bool);

// saves_verify: what the game's ExtractFile writes for the entry, into a scratch memory file.
bool gameExtract(void* zip, void* name, size_t usize, std::vector<uint8_t>& out) {
    alignas(16) uint8_t file[0x100] = {};
    void* blob[3] = {};
    out.assign(usize + 4096, 0);
    reinterpret_cast<CtorFn>(game::rva(addr::MemoryFile_Ctor))(file, out.data(), static_cast<int>(out.size()), blob,
                                                               0, 1, false, false);
    const bool r = g_extract(zip, file, name);
    const int len = fileLength(file);
    reinterpret_cast<void (*)(void*)>(game::rva(addr::MemoryFile_Dtor))(file);
    if (blob[0] || len < 0) return false;
    out.resize(static_cast<size_t>(len));
    return r;
}

// bool CZipArchive::ExtractFile(this, CFile* out, CString* name)
bool hkExtract(void* zip, void* out, void* name) {
    if (!zip || !out || !name) return g_extract(zip, out, name);
    const uint16_t count = rd<uint16_t>(zip, 0x32);
    auto* const* headers = rd<uint8_t* const*>(zip, 0x10);
    void* arc = rd<void*>(zip, 0x00);
    if (!headers || !arc) return g_extract(zip, out, name);
    const char* want = cstr(name);
    const uint8_t* e = nullptr;
    for (uint16_t i = 0; i < count; ++i) {
        const char* n = headers[i] ? rd<const char*>(headers[i], 0x30) : nullptr;
        if (!n) break;   // the game gives up here too
        if (strcmp(n, want) == 0) {
            e = headers[i];
            break;
        }
    }
    if (!e) return g_extract(zip, out, name);
    const uint16_t flags = rd<uint16_t>(e, 0x08), method = rd<uint16_t>(e, 0x0A);
    const uint32_t crc = rd<uint32_t>(e, 0x10), csize = rd<uint32_t>(e, 0x14), usize = rd<uint32_t>(e, 0x18);
    if (method != 8 || (flags & 8) || usize < (64u << 10) || usize > static_cast<uint32_t>(kMaxInput) || csize == 0 ||
        csize > static_cast<uint32_t>(kMaxInput))
        return g_extract(zip, out, name);
    const int64_t t0 = qpc();
    // The local header, read and checked as the game does.
    fileSeek(arc, static_cast<int>(rd<uint32_t>(e, 0x2A)));
    uint8_t lh[30];
    if (!fileRead(arc, lh, 30) || rd<uint32_t>(lh, 0) != 0x04034B50u || rd<uint16_t>(lh, 4) != rd<uint16_t>(e, 0x06) ||
        rd<uint16_t>(lh, 6) != flags || rd<uint16_t>(lh, 8) != method || rd<uint16_t>(lh, 10) != rd<uint16_t>(e, 0x0C) ||
        rd<uint16_t>(lh, 12) != rd<uint16_t>(e, 0x0E) || rd<uint16_t>(lh, 26) != rd<uint16_t>(e, 0x1C) ||
        rd<uint32_t>(lh, 14) != crc || rd<uint32_t>(lh, 18) != csize || rd<uint32_t>(lh, 22) != usize) {
        g_inFallbacks.fetch_add(1);
        return g_extract(zip, out, name);
    }
    std::vector<uint8_t> packed, plain;   // not kept: ExtractFile runs on TBB workers, a save is ~40 MB
    const uint16_t nameLen = rd<uint16_t>(lh, 26), extraLen = rd<uint16_t>(lh, 28);
    packed.resize(std::max<size_t>(csize, static_cast<size_t>(nameLen) + extraLen));
    if ((nameLen && !fileRead(arc, packed.data(), nameLen)) || (extraLen && !fileRead(arc, packed.data(), extraLen))) {
        g_inFallbacks.fetch_add(1);
        return g_extract(zip, out, name);
    }
    packed.resize(csize);
    plain.resize(usize);
    thread_local libdeflate_decompressor* dec = nullptr;
    if (!dec) dec = libdeflate_alloc_decompressor();
    size_t got = 0;
    const bool ok = dec && fileRead(arc, packed.data(), static_cast<int>(csize)) &&
                    libdeflate_deflate_decompress(dec, packed.data(), csize, plain.data(), usize, &got) ==
                        LIBDEFLATE_SUCCESS &&
                    got == usize && libdeflate_crc32(0, plain.data(), usize) == crc;
    if (!ok) {
        g_inFallbacks.fetch_add(1);
        return g_extract(zip, out, name);
    }
    const double ms = (qpc() - t0) * msPerTick();   // before the check, which runs the game's too
    if (g_verify) {
        std::vector<uint8_t> game;
        if ((!gameExtract(zip, name, usize, game) || game != plain) && g_inMismatch.fetch_add(1) < 16)
            logf("saves: inflated entry %s of %u bytes DIFFERS (the game's %zu)", want, usize, game.size());
    }
    for (size_t at = 0; at < usize;) {   // the game writes in pieces too; one call per 64 MB
        const size_t n = std::min<size_t>(usize - at, 64u << 20);
        fileWrite(out, plain.data() + at, static_cast<int64_t>(n));
        at += n;
    }
    if (usize >= (1u << 20))
        logf("saves: unzip entry %s %.1f -> %.1f MB in %.0f ms (libdeflate, thread %lu; %llu differ%s; %llu entries "
             "left to the game's)", want,
             csize / 1048576.0, usize / 1048576.0, ms, GetCurrentThreadId(),
             static_cast<unsigned long long>(g_inMismatch.load()), g_verify ? ", checked against the game's" : "",
             static_cast<unsigned long long>(g_inFallbacks.load()));
    return true;
}

} // namespace

bool installSaveZip(bool verify) {
    g_verify = verify;
    bool ok = hook(addr::Zip_WriteDeflateCompressed, &hkDeflate, &g_deflate, "CZipArchive::WriteDeflateCompressed");
    ok &= hook(addr::Zip_ExtractFile, &hkExtract, &g_extract, "CZipArchive::ExtractFile");
    return ok;
}


} // namespace perf::patches
