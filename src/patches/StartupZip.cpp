// startup_zip: a file read whole out of a zip archive is inflated by libdeflate in one call. docs/startup.md.
//
// DLC music (dlc/*/*.zip, ~600 MB of .ogg, stored deflated) is read whole by AudioMusicOpen on the main thread before
// the loading thread even starts, and meshes (.mesh, ~260 MB) whole by the loading thread. PhysFS's ZIP_read inflates
// with miniz's mz_inflate(Z_SYNC_FLUSH), 16 KB of input at a time, through miniz's own 32 KB window and a memcpy:
// ~2 s of the main thread and ~0.7 s of the loading thread (hs_104). On the first read of a deflated entry from its
// start the patch reads the entry's compressed bytes from the archive in one go and inflates them with libdeflate:
// straight into the caller's buffer when it asks for the whole entry, otherwise (music comes in 128 KB reads) into a
// shadow copy that the following reads are served from. Deflate output is defined by the input, so the bytes are the
// same; any failure (short read, a stream libdeflate rejects or that does not give exactly the entry's size) puts the
// archive position back and the game's ZIP_read does it all as before.
//
// Layout (B: decompilation of ZIP_read, zip_read_decrypt, ZIP_seek, ZIP_openRead; PhysFS 3.x zip.c):
//   PHYSFS_Io: opaque +0x08, read +0x10, seek +0x20, tell +0x28.
//   ZIPfileinfo (io->opaque): entry +0x00, io (the archive, its own duplicate, positioned at the entry's data by
//     ZIP_openRead and by a backward ZIP_seek) +0x08, compressed_position u32 +0x10, uncompressed_position u32 +0x14,
//     z_stream +0x38 (avail_in u32 +0x40, total_out u32 +0x54).
//   ZIPentry: general_bits u16 +0x44 (bit 0 = traditional encryption), compression_method u16 +0x46 (8 = deflate),
//     compressed_size u64 +0x50, uncompressed_size u64 +0x58.
// A file served by the patch has compressed_position = compressed_size, a fresh z_stream (total_out 0) and its
// uncompressed_position where the reader is - a state the game's own reads never make (there total_out grows with
// uncompressed_position), so the patch knows its files without bookkeeping in them. tell and length read the
// positions and sizes; ZIP_seek backwards resets the stream and the archive position as for any file (a fresh stream
// is fine for its inflateEnd, and ZIP_destroy's), forwards it reads through ZIP_read, i.e. from the shadow; a read at
// the end returns 0 without an error, as the game's. Should a served file lose its shadow (more than kMaxShadows
// files half read at once), the next read puts it back the game's way: ZIP_seek to 0 (reset), ZIP_seek to where it
// was (reads forward - into a new shadow). Each successful read sets the PhysFS error code to 0, as the game's last
// successful inflate step does.
#include <windows.h>

#include <libdeflate.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

struct PhysfsIo {
    uint32_t version;
    void* opaque;
    int64_t (*read)(PhysfsIo*, void*, uint64_t);
    void* write;
    int (*seek)(PhysfsIo*, uint64_t);
    int64_t (*tell)(PhysfsIo*);
};

template <class T>
T& at(void* p, uint32_t off) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(p) + off); }

// ZIPfileinfo / ZIPentry fields (header comment)
uint32_t& cpos(void* fi) { return at<uint32_t>(fi, 0x10); }
uint32_t& upos(void* fi) { return at<uint32_t>(fi, 0x14); }
uint32_t availIn(void* fi) { return at<uint32_t>(fi, 0x40); }
uint32_t totalOut(void* fi) { return at<uint32_t>(fi, 0x54); }

constexpr uint64_t kMinBytes = 4096;            // smaller entries: not worth it
constexpr uint64_t kMaxBytes = 1ull << 30;      // sanity; nothing in the game is near
constexpr size_t kKeepBuffer = 32u << 20;       // a thread keeps at most this much compressed buffer
constexpr size_t kMaxShadows = 8;               // files half read at once (music: one at a time)

using SetErrFn = void (*)(int32_t);
SetErrFn g_setErr = nullptr;
int64_t (*g_zipRead)(PhysfsIo*, void*, uint64_t) = nullptr;
bool g_installed = false;
bool g_verify = false;

std::atomic<uint64_t> g_files{0}, g_bytes{0}, g_fallbacks{0}, g_mismatch{0}, g_repairs{0}, g_evicted{0};

struct Shadow {
    void* fi = nullptr;
    void* entry = nullptr;
    uint64_t use = 0;
    std::vector<uint8_t> data;
};
SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<std::unique_ptr<Shadow>> g_shadows;   // under g_lock
uint64_t g_useClock = 0;

// Reads the entry's compressed bytes (the archive is at their start) and inflates them into dst (usize bytes).
// On failure the archive is put back where it was.
bool inflateWhole(void* fi, void* entry, void* dst) {
    const uint64_t csize = at<uint64_t>(entry, 0x50), usize = at<uint64_t>(entry, 0x58);
    PhysfsIo* arc = at<PhysfsIo*>(fi, 0x08);
    const int64_t start = arc->tell(arc);
    if (start < 0) return false;
    thread_local std::vector<uint8_t> packed;
    thread_local libdeflate_decompressor* dec = nullptr;
    if (!dec) dec = libdeflate_alloc_decompressor();
    bool ok = dec != nullptr;
    if (ok) {
        if (packed.size() < csize) packed.resize(static_cast<size_t>(csize));
        uint64_t got = 0;
        while (got < csize) {
            const int64_t n = arc->read(arc, packed.data() + got, csize - got);
            if (n <= 0) break;
            got += static_cast<uint64_t>(n);
        }
        size_t out = 0;
        ok = got == csize && libdeflate_deflate_decompress(dec, packed.data(), static_cast<size_t>(csize), dst,
                                                           static_cast<size_t>(usize), &out) == LIBDEFLATE_SUCCESS &&
             out == usize;
    }
    if (packed.size() > kKeepBuffer) std::vector<uint8_t>().swap(packed);
    if (!ok) {
        g_fallbacks.fetch_add(1, std::memory_order_relaxed);
        arc->seek(arc, static_cast<uint64_t>(start));
    }
    return ok;
}

// startup_verify: the game reads the whole entry too (from the same start) and the bytes are compared; then the file
// is reset by the game's own ZIP_seek to 0. Leaves the file fresh, as it came.
void verifyWhole(PhysfsIo* io, void* fi, void* entry, const uint8_t* mine) {
    const uint64_t usize = at<uint64_t>(entry, 0x58);
    PhysfsIo* arc = at<PhysfsIo*>(fi, 0x08);
    arc->seek(arc, at<uint64_t>(entry, 0x38));   // the data start, where ZIP_openRead put it
    std::vector<uint8_t> game(static_cast<size_t>(usize));
    uint64_t got = 0;
    while (got < usize) {
        const int64_t n = g_zipRead(io, game.data() + got, usize - got);
        if (n <= 0) break;
        got += static_cast<uint64_t>(n);
    }
    if ((got != usize || memcmp(game.data(), mine, static_cast<size_t>(usize)) != 0) &&
        g_mismatch.fetch_add(1, std::memory_order_relaxed) < 16)
        logf("startup_zip: entry of %llu bytes DIFFERS (the game read %llu)", static_cast<unsigned long long>(usize),
             static_cast<unsigned long long>(got));
    io->seek(io, 0);
}

Shadow* findLocked(void* fi, void* entry) {
    for (auto& s : g_shadows)
        if (s->fi == fi && s->entry == entry) return s.get();
    return nullptr;
}

void dropLocked(Shadow* sh) {
    for (size_t i = 0; i < g_shadows.size(); ++i)
        if (g_shadows[i].get() == sh) {
            g_shadows.erase(g_shadows.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
}

// Serves len bytes at the file's position from its shadow; drops the shadow at the end.
int64_t serve(void* fi, void* entry, void* buf, uint64_t len) {
    const uint64_t usize = at<uint64_t>(entry, 0x58);
    AcquireSRWLockExclusive(&g_lock);
    Shadow* sh = findLocked(fi, entry);
    if (!sh) {
        ReleaseSRWLockExclusive(&g_lock);
        return -1;
    }
    const uint64_t pos = upos(fi);
    const uint64_t n = len < usize - pos ? len : usize - pos;
    memcpy(buf, sh->data.data() + pos, static_cast<size_t>(n));
    upos(fi) = static_cast<uint32_t>(pos + n);
    sh->use = ++g_useClock;
    if (pos + n == usize) dropLocked(sh);
    ReleaseSRWLockExclusive(&g_lock);
    g_setErr(0);
    return static_cast<int64_t>(n);
}

int64_t hkZipRead(PhysfsIo* io, void* buf, uint64_t len) {
    void* fi = io ? io->opaque : nullptr;
    void* entry = fi ? at<void*>(fi, 0x00) : nullptr;
    if (!entry || !buf || len == 0) return g_zipRead(io, buf, len);
    const uint64_t csize = at<uint64_t>(entry, 0x50), usize = at<uint64_t>(entry, 0x58);
    if (at<uint16_t>(entry, 0x46) != 8 || (at<uint16_t>(entry, 0x44) & 1) != 0 || usize < kMinBytes ||
        usize > kMaxBytes || csize == 0 || csize > kMaxBytes || availIn(fi) != 0 || totalOut(fi) != 0)
        return g_zipRead(io, buf, len);

    if (cpos(fi) == 0 && upos(fi) == 0) {   // a fresh file
        if (len >= usize && !g_verify) {   // the whole entry at once: straight into the caller's buffer
            if (!inflateWhole(fi, entry, buf)) return g_zipRead(io, buf, len);
            cpos(fi) = static_cast<uint32_t>(csize);
            upos(fi) = static_cast<uint32_t>(usize);
            g_setErr(0);
            g_files.fetch_add(1, std::memory_order_relaxed);
            g_bytes.fetch_add(usize, std::memory_order_relaxed);
            return static_cast<int64_t>(usize);
        }
        auto sh = std::make_unique<Shadow>();
        sh->data.resize(static_cast<size_t>(usize));
        if (!inflateWhole(fi, entry, sh->data.data())) return g_zipRead(io, buf, len);
        if (g_verify) verifyWhole(io, fi, entry, sh->data.data());
        cpos(fi) = static_cast<uint32_t>(csize);   // marks the file as served from a shadow (header comment)
        sh->fi = fi;
        sh->entry = entry;
        AcquireSRWLockExclusive(&g_lock);
        if (Shadow* old = findLocked(fi, entry)) dropLocked(old);   // a destroyed file's, at the same address
        sh->use = ++g_useClock;
        g_shadows.push_back(std::move(sh));
        if (g_shadows.size() > kMaxShadows) {   // the least recently read goes; its file is repaired on its next read
            size_t lru = 0;
            for (size_t i = 1; i < g_shadows.size(); ++i)
                if (g_shadows[i]->use < g_shadows[lru]->use) lru = i;
            g_shadows.erase(g_shadows.begin() + static_cast<ptrdiff_t>(lru));
            g_evicted.fetch_add(1, std::memory_order_relaxed);
        }
        ReleaseSRWLockExclusive(&g_lock);
        g_files.fetch_add(1, std::memory_order_relaxed);
        g_bytes.fetch_add(usize, std::memory_order_relaxed);
        const int64_t n = serve(fi, entry, buf, len);
        return n >= 0 ? n : g_zipRead(io, buf, len);
    }

    if (cpos(fi) == csize && upos(fi) > 0 && upos(fi) < usize) {   // one of ours (header comment)
        const int64_t n = serve(fi, entry, buf, len);
        if (n >= 0) return n;
        // Its shadow is gone: back to where it was the game's way (ZIP_seek resets, then reads forward through here).
        g_repairs.fetch_add(1, std::memory_order_relaxed);
        const uint32_t pos = upos(fi);
        if (!io->seek(io, 0) || !io->seek(io, pos)) return g_zipRead(io, buf, len);
        if (cpos(fi) == csize && totalOut(fi) == 0) {
            const int64_t m = serve(fi, entry, buf, len);
            if (m >= 0) return m;
        }
    }
    return g_zipRead(io, buf, len);
}

} // namespace

bool installStartupZip(bool verify) {
    g_verify = verify;
    g_setErr = reinterpret_cast<SetErrFn>(game::rva(addr::Physfs_SetErrorCode));
    g_installed = hook(addr::Physfs_ZipRead, &hkZipRead, &g_zipRead, "PhysFS ZIP_read");
    return g_installed;
}

void reportStartupZip() {
    if (!g_installed) return;
    AcquireSRWLockShared(&g_lock);
    const size_t open = g_shadows.size();
    ReleaseSRWLockShared(&g_lock);
    logf("startup_zip: %llu zip entries inflated by libdeflate (%.0f MB), %llu left to the game's, %llu files repaired, "
         "%llu shadows evicted, %zu held; %llu differ%s",
         static_cast<unsigned long long>(g_files.load()), static_cast<double>(g_bytes.load()) / (1 << 20),
         static_cast<unsigned long long>(g_fallbacks.load()), static_cast<unsigned long long>(g_repairs.load()),
         static_cast<unsigned long long>(g_evicted.load()), open,
         static_cast<unsigned long long>(g_mismatch.load()), g_verify ? " (verified against the game's)" : " (not verified)");
}

} // namespace perf::patches
