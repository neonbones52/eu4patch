// Modified for EU4Perf (2026-12-06), from EU4 Performance Accelerator by nsYW, sdk/clausewitz_kit commit 1cc264f
// (GPL-3.0, third_party/nsyw/README.md). Changes: the IAT hooks of GetFileAttributesExW/CreateFileW and the PhysFS
// export resolver are removed (EU4Perf hooks PhysFS itself, through its own MinHook wrapper), with their includes
// (compat_shield.h, hook_util.h) and globals; times are converted by the game's own FileTimeToPhysfsTime (local time
// zone and _mktime64, not plain arithmetic), remembered per FILETIME value, so the cache gives exactly the game's
// PHYSFS_Stat; ReclaimNow and the helpers only the IAT hooks used are gone; gfx\ and builtin_dlc\ are allowed user
// subfolders, and an allowed subfolder matches by itself too (IsAllowedUserSubdir).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include "physfs_vfs_cache.h"
#include "umbra_map.h"
#include <cstring>
#include <unordered_map>

namespace ckit::vfs {

namespace {

struct TransparentSvHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept {
        return static_cast<size_t>(eng::algo::HashStringView64(sv));
    }
};

struct TransparentSvEq {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept {
        return a == b;
    }
};

struct CachedFileEntry {
    DWORD    attrs;
    int64_t  filesize;
    FILETIME ft_create;
    FILETIME ft_access;
    FILETIME ft_write;
};

struct CachedDir {
    bool  exists = false;
    bool  has_case_collision = false;
    DWORD dir_err = ERROR_PATH_NOT_FOUND;
    std::unordered_map<std::string, CachedFileEntry, TransparentSvHash, TransparentSvEq> entries;
};

std::string NormalizePathLower(std::string_view src) {
    std::string out;
    out.reserve(src.size() + 1u);
    bool prev_sep = false;
    for (char raw : src) {
        char ch = (raw == '/') ? '\\' : raw;
        if (ch == '\\') {
            if (prev_sep) continue;
            prev_sep = true;
        } else {
            prev_sep = false;
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        }
        out.push_back(ch);
    }
    return out;
}

std::string NormalizeDirPrefixLower(std::string_view src) {
    std::string out = NormalizePathLower(src);
    if (!out.empty() && out.back() != '\\') {
        out.push_back('\\');
    }
    return out;
}

bool HasPathSeg(const char* norm, size_t nlen, const char* seg) {
    size_t slen = std::strlen(seg);
    const char* p = norm;
    while ((p = std::strchr(p, '\\')) != nullptr) {
        size_t rem = nlen - static_cast<size_t>((p + 1) - norm);
        if (rem >= slen && std::memcmp(p + 1, seg, slen) == 0) {
            if (rem == slen || p[1 + slen] == '\\') return true;
        }
        ++p;
    }
    return false;
}

bool IsAllowedUserSubdir(const char* sub) {
    static constexpr const char* kRoSubdirs[] = {
        "mod\\", "common\\", "interface\\", "history\\", "events\\",
        "decisions\\", "missions\\", "localisation\\",
        "music\\", "sound\\", "dlc\\", "tutorial\\",
        "customizable_localization\\", "scripted_effects\\", "scripted_triggers\\",
        "hints\\", "loadingscreens\\",
        "gfx\\", "builtin_dlc\\"   // EU4Perf: looked up in the GOG user folder at start-up; nothing writes there
    };
    for (const char* prefix : kRoSubdirs) {
        size_t plen_k = std::strlen(prefix);
        if (std::strncmp(sub, prefix, plen_k) == 0) return true;
        // EU4Perf: the subfolder itself too ("<user>\gfx"; PhysFS asks for it before every file under it)
        if (std::strncmp(sub, prefix, plen_k - 1) == 0 && sub[plen_k - 1] == '\0') return true;
    }
    return false;
}

// EU4Perf: the game's PhysFS converts a FILETIME through the local time zone and _mktime64 (FUN_1419eeea0 in the GOG
// build), which differs from (ticks - 1970) / 10^7 around a change of daylight saving time. So the game's function
// converts, and each result is remembered by its FILETIME (the time zone does not change during start-up). A failed
// conversion (-1) is not remembered: the game's function also sets the PhysFS error code then, every time.
struct TimeSlot {
    std::atomic<uint64_t> key{0};   // 0 empty, 1 being written, otherwise the FILETIME
    int64_t               value = 0;
};
constexpr uint32_t kTimeSlots = 1u << 16;
TimeSlot g_time_memo[kTimeSlots];

inline int64_t GameFileTimeToUnix(const FILETIME& ft, FallbackFileTimeFn game_fn) {
    const uint64_t key = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    if (key <= 1u) return game_fn(&ft);
    uint32_t idx = static_cast<uint32_t>(eng::algo::RapidMix(key)) & (kTimeSlots - 1u);
    for (uint32_t probe = 0; probe < 8u; ++probe, idx = (idx + 1u) & (kTimeSlots - 1u)) {
        TimeSlot& sl = g_time_memo[idx];
        uint64_t k = sl.key.load(std::memory_order_acquire);
        if (k == key) return sl.value;
        if (k == 1u) continue;
        if (k == 0u) {
            const int64_t v = game_fn(&ft);
            if (v != -1 && sl.key.compare_exchange_strong(k, 1u, std::memory_order_acq_rel)) {
                sl.value = v;
                sl.key.store(key, std::memory_order_release);
            }
            return v;
        }
    }
    return game_fn(&ft);
}

CachedDir* ScanDirectoryOneShot(std::string_view parent_orig, bool& out_can_cache) {
    out_can_cache = false;
    wchar_t wpat[1040];
    if (parent_orig.size() + 3 >= 1030) return nullptr;
    for (size_t i = 0; i < parent_orig.size(); ++i) {
        wpat[i] = static_cast<wchar_t>(static_cast<uint8_t>(parent_orig[i]));
    }
    size_t wn = parent_orig.size();
    wpat[wn++] = L'\\';
    wpat[wn++] = L'*';
    wpat[wn]   = L'\0';

    WIN32_FIND_DATAW ffd{};
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &ffd, FindExSearchNameMatch,
                                nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            auto* d = new CachedDir();
            d->exists = false;
            d->dir_err = err;
            out_can_cache = true;
            return d;
        }
        return nullptr;
    }

    auto* d = new CachedDir();
    d->exists = true;
    d->entries.reserve(64);
    do {
        const wchar_t* nm = ffd.cFileName;
        if (nm[0] == L'.' && (nm[1] == L'\0' || (nm[1] == L'.' && nm[2] == L'\0'))) continue;
        char ascii_lower[260];
        size_t alen = 0;
        bool pure_ascii = true;
        bool too_long_ascii = false;
        for (const wchar_t* wp = nm; *wp; ++wp) {
            wchar_t wc = *wp;
            if (wc >= 0x80u) { pure_ascii = false; break; }
            if (alen >= 259u) { too_long_ascii = true; break; }
            uint8_t c = static_cast<uint8_t>(wc);
            if (c >= 'A' && c <= 'Z') c = static_cast<uint8_t>(c + 32);
            ascii_lower[alen++] = static_cast<char>(c);
        }
        if (too_long_ascii) {
            d->has_case_collision = true;
            continue;
        }
        if (!pure_ascii || alen == 0u) continue;
        ascii_lower[alen] = '\0';

        CachedFileEntry fe{};
        fe.attrs     = ffd.dwFileAttributes;
        fe.filesize  = (static_cast<int64_t>(ffd.nFileSizeHigh) << 32) | static_cast<int64_t>(ffd.nFileSizeLow);
        fe.ft_create = ffd.ftCreationTime;
        fe.ft_access = ffd.ftLastAccessTime;
        fe.ft_write  = ffd.ftLastWriteTime;
        auto ins = d->entries.emplace(std::string(ascii_lower, alen), fe);
        if (!ins.second) {
            d->has_case_collision = true;
        }
    } while (FindNextFileW(h, &ffd));
    FindClose(h);

    out_can_cache = true;
    return d;
}

}

struct PhysfsVfsCache::Impl {
    SRWLOCK       lock = SRWLOCK_INIT;
    VfsPathPolicy policy{};
    uint64_t      inv_epoch = 0;
    std::unordered_map<std::string, CachedDir*, TransparentSvHash, TransparentSvEq> dir_cache;

    bool NormalizeAndCheck(const char* fname,
                           char (&norm)[1024], char (&orig)[1024],
                           std::string_view& out_parent_lower,
                           std::string_view& out_parent_orig,
                           std::string_view& out_base_lower) const {
        if (!fname) return false;
        size_t nlen = 0;
        bool prev_sep = false;
        for (const char* p = fname; *p; ++p) {
            uint8_t c = static_cast<uint8_t>(*p);
            if (c >= 0x80u || c < 0x20u) return false;
            if (c == '*' || c == '?') return false;
            if (c == ':' && nlen != 1u) return false;
            uint8_t lc = c;
            if (c == '/' || c == '\\') {
                if (prev_sep) continue;
                c = '\\';
                lc = '\\';
                prev_sep = true;
            } else {
                prev_sep = false;
                if (lc >= 'A' && lc <= 'Z') lc = static_cast<uint8_t>(lc + 32);
            }
            if (nlen >= 1000u) return false;
            orig[nlen] = static_cast<char>(c);
            norm[nlen] = static_cast<char>(lc);
            ++nlen;
        }
        while (nlen > 3u && norm[nlen - 1] == '\\') --nlen;
        if (nlen < 4u) return false;
        if (!(norm[0] >= 'a' && norm[0] <= 'z' && norm[1] == ':' && norm[2] == '\\')) return false;
        norm[nlen] = '\0';
        orig[nlen] = '\0';

        if (std::strstr(norm, "\\..") || std::strstr(norm, "\\.\\") || std::strchr(norm, '~')) return false;

        static constexpr const char* kDenySegs[] = {
            "logs", "save games", "shadercache", "shader_cache", "dumps", "screenshots",
            "map\\cache", "cache", "fonts", "gfx\\fonts", "gui\\fonts", "plugins",
            "pdx_online_assets", "crashes", "pops_filestorage", "playsets"
        };
        for (const char* seg : kDenySegs) {
            if (HasPathSeg(norm, nlen, seg)) return false;
        }
        for (const auto& seg : policy.extra_deny_segments) {
            if (!seg.empty() && HasPathSeg(norm, nlen, seg.c_str())) return false;
        }
        if (std::strstr(norm, "flagfiles") || std::strstr(norm, "settings.txt") ||
            std::strstr(norm, "dlc_load.json") || std::strstr(norm, "continue_game.json") ||
            std::strstr(norm, "pdx_settings") || std::strstr(norm, "dlc_signature") ||
            std::strstr(norm, "shader_cache") || std::strstr(norm, "playsets") ||
            std::strstr(norm, ".fnt") || std::strstr(norm, ".ttf") ||
            std::strstr(norm, ".otf") || std::strstr(norm, ".dds") ||
            std::strstr(norm, ".cso") || std::strstr(norm, ".fxc") ||
            std::strstr(norm, ".spv") || std::strstr(norm, ".log") ||
            std::strstr(norm, ".json") || std::strstr(norm, ".sqlite") ||
            std::strstr(norm, ".dxbc") || std::strstr(norm, ".cache") ||
            std::strstr(norm, ".tmp") || std::strstr(norm, ".sav") ||
            std::strstr(norm, ".hoi4") || std::strstr(norm, ".eu4") ||
            std::strstr(norm, ".ck3") || std::strstr(norm, ".v3") ||
            std::strstr(norm, ".eu5") || std::strstr(norm, ".rome")) {
            return false;
        }
        for (const auto& sub : policy.extra_deny_substrings) {
            if (!sub.empty() && std::strstr(norm, sub.c_str())) return false;
        }

        bool allowed = false;
        if (!policy.user_dir_lower.empty()) {
            size_t ulen = policy.user_dir_lower.size();
            if (nlen + 1 == ulen && std::memcmp(norm, policy.user_dir_lower.data(), nlen) == 0) {
                return false;
            }
            if (nlen >= ulen && std::memcmp(norm, policy.user_dir_lower.data(), ulen) == 0) {
                if (!IsAllowedUserSubdir(norm + ulen)) return false;
                allowed = true;
            }
        }
        if (!allowed) {
            if (!policy.game_dir_lower.empty() && nlen >= policy.game_dir_lower.size() &&
                std::memcmp(norm, policy.game_dir_lower.data(), policy.game_dir_lower.size()) == 0) {
                allowed = true;
            } else if ((!policy.workshop_marker.empty() && std::strstr(norm, policy.workshop_marker.c_str())) ||
                       (!policy.user_mod_marker.empty() && std::strstr(norm, policy.user_mod_marker.c_str()))) {
                allowed = true;
            } else if (!policy.user_root_marker.empty()) {
                if (const char* uroot = std::strstr(norm, policy.user_root_marker.c_str())) {
                    allowed = IsAllowedUserSubdir(uroot + policy.user_root_marker.size());
                }
            }
        }
        if (!allowed) return false;

        const char* last_sep = std::strrchr(norm, '\\');
        if (!last_sep || last_sep <= norm + 2) return false;
        size_t plen = static_cast<size_t>(last_sep - norm);
        const char* bptr = last_sep + 1;
        size_t blen = nlen - plen - 1;
        if (blen == 0u || bptr[blen - 1] == '.' || bptr[blen - 1] == ' ') return false;

        out_parent_lower = std::string_view(norm, plen);
        out_parent_orig  = std::string_view(orig, plen);
        out_base_lower   = std::string_view(bptr, blen);
        return true;
    }

    enum class LookupResult : uint8_t {
        Miss   = 0,
        Found  = 1,
        NegHit = 2
    };

    LookupResult LookupEntry(const char* fname,
                             const std::atomic<bool>& startup_done,
                             std::atomic<uint32_t>& dirs_cached,
                             CachedFileEntry& out_entry,
                             FallbackFileTimeFn* out_fb,
                             uint32_t& out_win_err) {
        out_win_err = ERROR_FILE_NOT_FOUND;
        if (!fname || startup_done.load(std::memory_order_acquire)) return LookupResult::Miss;

        char norm[1024], orig[1024];
        std::string_view parent_lower, parent_orig, base;

        AcquireSRWLockShared(&lock);
        if (startup_done.load(std::memory_order_acquire)) {
            ReleaseSRWLockShared(&lock);
            return LookupResult::Miss;
        }
        if (!NormalizeAndCheck(fname, norm, orig, parent_lower, parent_orig, base)) {
            ReleaseSRWLockShared(&lock);
            return LookupResult::Miss;
        }

        CachedDir* dir = nullptr;
        auto it = dir_cache.find(parent_lower);
        if (it != dir_cache.end()) dir = it->second;

        if (!dir) {
            const uint64_t scan_ep = inv_epoch;
            ReleaseSRWLockShared(&lock);
            bool can_cache = false;
            CachedDir* scanned = ScanDirectoryOneShot(parent_orig, can_cache);
            if (!can_cache || !scanned) return LookupResult::Miss;

            AcquireSRWLockExclusive(&lock);
            if (startup_done.load(std::memory_order_acquire) || inv_epoch != scan_ep) {
                ReleaseSRWLockExclusive(&lock);
                delete scanned;
                return LookupResult::Miss;
            }
            auto ins = dir_cache.emplace(std::string(parent_lower), scanned);
            if (ins.second) {
                dir = scanned;
                dirs_cached.fetch_add(1u, std::memory_order_relaxed);
            } else {
                dir = ins.first->second;
                delete scanned;
            }
            LookupResult res = LookupResult::Miss;
            if (!dir->has_case_collision) {
                if (!dir->exists) {
                    out_win_err = dir->dir_err;
                    res = LookupResult::NegHit;
                } else {
                    auto fit = dir->entries.find(base);
                    if (fit == dir->entries.end()) {
                        out_win_err = ERROR_FILE_NOT_FOUND;
                        res = LookupResult::NegHit;
                    } else if ((fit->second.attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                        out_entry = fit->second;
                        if (out_fb) *out_fb = policy.fallback_ft_to_unix;
                        out_win_err = ERROR_SUCCESS;
                        res = LookupResult::Found;
                    }
                }
            }
            ReleaseSRWLockExclusive(&lock);
            return res;
        }

        if (dir->has_case_collision) {
            ReleaseSRWLockShared(&lock);
            return LookupResult::Miss;
        }
        if (!dir->exists) {
            out_win_err = dir->dir_err;
            ReleaseSRWLockShared(&lock);
            return LookupResult::NegHit;
        }
        auto fit = dir->entries.find(base);
        if (fit == dir->entries.end()) {
            out_win_err = ERROR_FILE_NOT_FOUND;
            ReleaseSRWLockShared(&lock);
            return LookupResult::NegHit;
        }

        out_entry = fit->second;
        if (out_fb) *out_fb = policy.fallback_ft_to_unix;
        ReleaseSRWLockShared(&lock);

        if (out_entry.attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
            return LookupResult::Miss;
        }
        out_win_err = ERROR_SUCCESS;
        return LookupResult::Found;
    }

    ~Impl() {
        for (auto& kv : dir_cache) {
            delete kv.second;
        }
        dir_cache.clear();
    }
};

PhysfsVfsCache::PhysfsVfsCache() : impl_(new Impl()) {}

PhysfsVfsCache::~PhysfsVfsCache() {
    delete impl_;
    impl_ = nullptr;
}

void PhysfsVfsCache::Configure(const VfsPathPolicy& policy) {
    AcquireSRWLockExclusive(&impl_->lock);
    for (auto& kv : impl_->dir_cache) {
        delete kv.second;
    }
    impl_->dir_cache.clear();
    dirs_cached_.store(0u, std::memory_order_relaxed);
    ++impl_->inv_epoch;

    impl_->policy = policy;
    impl_->policy.game_dir_lower   = NormalizeDirPrefixLower(impl_->policy.game_dir_lower);
    impl_->policy.user_dir_lower   = NormalizeDirPrefixLower(impl_->policy.user_dir_lower);
    impl_->policy.workshop_marker  = NormalizePathLower(impl_->policy.workshop_marker);
    impl_->policy.user_mod_marker  = NormalizePathLower(impl_->policy.user_mod_marker);
    impl_->policy.user_root_marker = NormalizeDirPrefixLower(impl_->policy.user_root_marker);
    for (auto& seg : impl_->policy.extra_deny_segments) {
        seg = NormalizePathLower(seg);
    }
    for (auto& sub : impl_->policy.extra_deny_substrings) {
        sub = NormalizePathLower(sub);
    }

    startup_done_.store(false, std::memory_order_release);
    ReleaseSRWLockExclusive(&impl_->lock);
}

bool PhysfsVfsCache::TryStat(const char* fname,
                             PhysfsStat* st,
                             int& out_ret,
                             bool& out_is_neg,
                             uint32_t& out_win_err) {
    out_is_neg = false;
    out_win_err = ERROR_FILE_NOT_FOUND;
    if (!st) return false;

    CachedFileEntry fe{};
    FallbackFileTimeFn fb_ft = nullptr;
    uint32_t win_err = ERROR_FILE_NOT_FOUND;
    const auto res = impl_->LookupEntry(fname, startup_done_, dirs_cached_, fe, &fb_ft, win_err);
    if (res == Impl::LookupResult::Miss) return false;
    if (res == Impl::LookupResult::NegHit) {
        out_ret = 0;
        out_is_neg = true;
        out_win_err = win_err;
        return true;
    }

    if (!fb_ft) return false;   // EU4Perf: no game converter, no cached answer
    // EU4Perf: in the game's order (write, access, creation) - it matters only for the error code of a failure
    st->modtime    = GameFileTimeToUnix(fe.ft_write, fb_ft);
    st->accesstime = GameFileTimeToUnix(fe.ft_access, fb_ft);
    st->createtime = GameFileTimeToUnix(fe.ft_create, fb_ft);
    st->readonly   = (fe.attrs & FILE_ATTRIBUTE_READONLY) ? 1 : 0;
    if (fe.attrs & FILE_ATTRIBUTE_DIRECTORY) {
        st->filesize = 0;
        st->filetype = 1;
    } else if (fe.attrs & 0x1040u) {
        st->filesize = fe.filesize;
        st->filetype = 3;
    } else {
        st->filesize = fe.filesize;
        st->filetype = 0;
    }
    out_ret = 1;
    return true;
}

void PhysfsVfsCache::InvalidatePath(const char* fname) {
    if (!fname || startup_done_.load(std::memory_order_acquire)) return;
    char norm[1024], orig[1024];
    std::string_view parent_lower, parent_orig, base;

    AcquireSRWLockShared(&impl_->lock);
    if (startup_done_.load(std::memory_order_acquire) ||
        !impl_->NormalizeAndCheck(fname, norm, orig, parent_lower, parent_orig, base)) {
        ReleaseSRWLockShared(&impl_->lock);
        return;
    }
    ReleaseSRWLockShared(&impl_->lock);

    AcquireSRWLockExclusive(&impl_->lock);
    if (!startup_done_.load(std::memory_order_acquire)) {
        ++impl_->inv_epoch;
        auto it = impl_->dir_cache.find(parent_lower);
        if (it != impl_->dir_cache.end()) {
            delete it->second;
            impl_->dir_cache.erase(it);
        }
        std::string_view self_lower(norm);
        auto it_self = impl_->dir_cache.find(self_lower);
        if (it_self != impl_->dir_cache.end()) {
            delete it_self->second;
            impl_->dir_cache.erase(it_self);
        }
        dirs_cached_.store(static_cast<uint32_t>(impl_->dir_cache.size()), std::memory_order_relaxed);
    }
    ReleaseSRWLockExclusive(&impl_->lock);
}

void PhysfsVfsCache::InvalidateAll() {
    AcquireSRWLockExclusive(&impl_->lock);
    ++impl_->inv_epoch;
    for (auto& kv : impl_->dir_cache) {
        delete kv.second;
    }
    impl_->dir_cache.clear();
    dirs_cached_.store(0u, std::memory_order_relaxed);
    ReleaseSRWLockExclusive(&impl_->lock);
}

void PhysfsVfsCache::ReclaimAfterStartup() {
    if (startup_done_.exchange(true, std::memory_order_acq_rel)) return;
    AcquireSRWLockExclusive(&impl_->lock);
    ++impl_->inv_epoch;
    for (auto& kv : impl_->dir_cache) {
        delete kv.second;
    }
    impl_->dir_cache.clear();
    dirs_cached_.store(0u, std::memory_order_relaxed);
    ReleaseSRWLockExclusive(&impl_->lock);
}

}
