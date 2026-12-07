#pragma once
// knowledge_index: what does not touch the game (tests/test_knowledge_index.cpp).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sb::knowledge_index {

// A relation row of a country S toward a country C: 72 bytes at S's rows + C.index * 72. The offsets are the
// ones 0x93FE30 and the functions its pair body calls use (symbols.toml pins their bytes).
constexpr std::size_t kRowSize = 72;
constexpr std::size_t kRowParent = 0x00;     // S's diplomacy object, which the body's three tests read
constexpr std::size_t kRowSpy = 0x18;        // int16; the body appends to a list from 100 on, both ways
constexpr std::size_t kRowShared = 0x1C;     // uint16, which the body sets to 0
constexpr std::size_t kRowAttitude = 0x25;   // with 0, 0xA758C0 is false
constexpr std::size_t kRowLastWar = 0x34;    // int32 date, read by the truce update 0xA675B0
constexpr std::size_t kRowSurrender = 0x38;  // int32 date; from year 2 on the body sets a byte of S

constexpr std::uint8_t kCultureBit = 0x10;  // a province of C has a culture of S's culture group
constexpr std::uint8_t kCoreBit = 0x08;     // S has a core on a province of C
constexpr std::uint8_t kClaimBit = 0x04;    // S has a claim on a province of C
constexpr std::uint8_t kColonyBit = 0x40;   // the colony-claim test holds for a province of C
constexpr std::uint8_t kWalkBits = kCultureBit | kCoreBit | kClaimBit | kColonyBit;
constexpr std::uint8_t kTruceBit = 0x01;
constexpr std::int32_t kYearZero = 43800000;  // 0xCFD70 subtracts it in 32 bits, which wraps below
constexpr std::int32_t kYearTwo = 43817520;   // the first hour of year 2 (0xCFD70)
// The lowest date 0xCFD70 gives a year <= 1 for; below it the subtraction wraps to a large year.
constexpr std::int32_t kYearLow = static_cast<std::int32_t>(-2147483647 - 1 + kYearZero);
constexpr std::int16_t kSpyLimit = 100;

// The country index of a tag as the game reads it: the low 16 bits of the high half, with their sign.
inline int TagIndex(std::uint64_t tag) noexcept { return static_cast<std::int16_t>(tag >> 32); }
// The tag names a country (its top byte, which the pair loop tests).
inline bool TagSet(std::uint64_t tag) noexcept { return (tag >> 56) != 0; }
// The tag's kind (byte 6): 1 skips the first distance test of the colony claim.
inline std::uint8_t TagKind(std::uint64_t tag) noexcept { return static_cast<std::uint8_t>(tag >> 48); }

template <typename T> inline T Load(const void* base, std::size_t offset) noexcept {
    T value;
    std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(T));
    return value;
}

// An array of 16-byte entries whose first 4 bytes are a country index (the sets and lists the pair body
// tests). A count out of range counts as holding it, so the body is the game's.
inline bool HoldsIndex(const unsigned char* data, std::int32_t count, int index) noexcept {
    if (count <= 0) return false;
    if (data == nullptr || count > (1 << 20)) return true;
    for (std::int32_t i = 0; i < count; ++i) {
        if (Load<std::int32_t>(data, static_cast<std::size_t>(i) * 16) == index) return true;
    }
    return false;
}

// A province's cores (+0x490..+0x498, 8-byte tags) hold S as the walk compares them: the 16-bit index only.
inline bool TagsHold(const std::uint64_t* b, const std::uint64_t* e, int index) noexcept {
    if (b == nullptr || e < b) return false;
    for (const std::uint64_t* t = b; t != e; ++t) {
        if (static_cast<std::int16_t>(*t >> 32) == static_cast<std::int16_t>(index)) return true;
    }
    return false;
}

// What the pair body 0x94152D..0x941DC7 reads. With every branch of it shut, the body only sets the row's
// +0x1C to 0 and clears bits 5 and 7 of +0x45; the truce update then changes nothing.
struct PairFacts {
    std::uint8_t rowFlags = 0;      // +0x46; bit 1 opens a branch
    std::uint8_t reverseFlags = 0;  // the same byte of C's row toward S
    std::uint8_t rowBits = 0;       // +0x45; bit 0 (truce) lets the truce update act
    std::uint8_t rowAttitude = 0;
    std::int16_t rowSpy = 0, reverseSpy = 0;
    std::int32_t rowSurrender = 0, rowLastWar = 0;
    std::int32_t today = 0, start = 0;  // the game's date and its start date
    bool atWarInSet = false;            // C is at war and in S's set the body tests then
    bool inLists = false;               // C in one of S's lists or sets the body tests, or S in C's
    bool coalition = false;             // S's coalition test holds and C has the same target
    bool parentHolds = false;           // one of the diplomacy object's three arrays holds C
    bool league = false;                // S's league answers true and C has the same league
};

inline bool BodyIsTrivial(const PairFacts& f) noexcept {
    if ((f.rowFlags & 2) != 0 || (f.reverseFlags & 2) != 0) return false;
    if (f.rowSpy >= kSpyLimit || f.reverseSpy >= kSpyLimit) return false;
    if (f.atWarInSet || f.inLists || f.coalition || f.parentHolds || f.league) return false;
    if (f.rowSurrender >= kYearTwo || f.rowSurrender < kYearLow) return false;
    if (f.rowAttitude != 0) return false;
    if ((f.rowBits & kTruceBit) != 0) return false;
    // The truce update acts when the last war is not after today and after the start date.
    if (f.rowLastWar <= f.today && f.rowLastWar > f.start) return false;
    return true;
}

// The row as the trivial body leaves it.
inline void ApplyTrivialBody(unsigned char* row) noexcept {
    row[kRowShared] = 0;
    row[kRowShared + 1] = 0;
    row[0x45] = static_cast<unsigned char>(row[0x45] & 0x5F);
}

// The four bits in the order of the registers the walk leaves them in.
struct WalkRegisters {
    std::uint64_t r15, rcx, r8, r9;
};
inline WalkRegisters Registers(std::uint8_t bits) noexcept {
    return {(bits & kCultureBit) ? 1u : 0u, (bits & kCoreBit) ? 1u : 0u, (bits & kColonyBit) ? 1u : 0u,
            (bits & kClaimBit) ? 1u : 0u};
}
// What 0x941FD7 writes from them into a +0x45 of `old`.
inline std::uint8_t WriteBits(std::uint8_t old, const WalkRegisters& r) noexcept {
    std::uint8_t v = static_cast<std::uint8_t>(old & 0xA3);
    if ((r.r15 & 0xFF) != 0) v |= kCultureBit;
    if ((r.rcx & 0xFF) != 0) v |= kCoreBit;
    if ((r.r8 & 0xFF) != 0) v |= kColonyBit;
    if ((r.r9 & 0xFF) != 0) v |= kClaimBit;
    return v;
}
// Whether 0x94201B calls 0x38B340: the claim bit of `old` (the +0x45 before the write) differs from r9b.
inline bool ClaimChanged(std::uint8_t old, const WalkRegisters& r) noexcept {
    return static_cast<std::uint8_t>((old >> 2) & 1) != static_cast<std::uint8_t>(r.r9 & 0xFF);
}
// The colony bit as 0x941FF6 leaves r8b for that call (neg): 0xFF or 0.
inline unsigned char ColonyArgument(const WalkRegisters& r) noexcept {
    return static_cast<unsigned char>(0u - static_cast<unsigned>(r.r8 & 0xFF));
}

// The loop head's filter (0x941480..0x9414EF): true when the element goes to 0x94205A without a pair body,
// for C's 16-bit index equal to S's, a tag without its set byte, a tag of kind 7, or the index of the rebels,
// the pirates or the natives.
inline bool LoopSkipsPair(std::uint64_t sTag, std::uint64_t cTag, int rebel, int pirate, int natives) noexcept {
    const int c = TagIndex(cTag);
    return c == TagIndex(sTag) || !TagSet(cTag) || TagKind(cTag) == 7 || c == rebel || c == pirate || c == natives;
}

// The bit of index `index` in the friend bitset (0x94206B..0x942098), set or cleared.
inline void SetFriendBit(std::uint32_t* words, int index, bool on) noexcept {
    const std::uint32_t bit = 1u << (static_cast<unsigned>(index) & 31u);
    std::uint32_t& w = words[static_cast<unsigned>(index) >> 5];
    w = on ? (w | bit) : (w & ~bit);
}

// What the index was built for. It serves a refresh only for the same key with nothing marked since: a save
// read or the game data setup bumps the session and marks it, so a load on the same date rebuilds it.
struct IndexKey {
    long session = 0;
    std::int32_t day = INT32_MIN;
    std::size_t provinces = 0;
    const void* base = nullptr;
    const void* probe = nullptr;
};
inline bool IndexFresh(const IndexKey& built, const IndexKey& now, bool dirty) noexcept {
    return !dirty && built.session == now.session && built.day == now.day && built.provinces == now.provinces &&
           built.base == now.base && built.probe == now.probe;
}

// Per country index, the provinces that hold it (among their cores, or their claims), each province once.
class Tally {
public:
    void Begin(std::size_t countries) { count_.assign(countries, 0); }
    // One province's indexes, repeats allowed.
    void AddProvince(const int* b, const int* e) {
        for (const int* i = b; i != e; ++i) {
            if (*i < 0 || static_cast<std::size_t>(*i) >= count_.size()) continue;
            bool repeat = false;
            for (const int* j = b; j != i && !repeat; ++j) repeat = *j == *i;
            if (!repeat) ++count_[static_cast<std::size_t>(*i)];
        }
    }
    // -1 for an index out of range.
    std::int32_t Count(int index) const noexcept {
        return index < 0 || static_cast<std::size_t>(index) >= count_.size() ? -1 : count_[static_cast<std::size_t>(index)];
    }

private:
    std::vector<std::int32_t> count_;
};

template <typename T> class Stamped;

// A country's list of provinces (each(fn) calls fn(id) for every entry): every distinct entry in range that the
// province confirms (confirms(id)) goes to onConfirmed(id), the others are counted in `unconfirmed`. Returns the
// confirmed count; when it equals the Tally's count the list holds every province that holds the index, so
// the list neither adds a phantom nor misses one. `listed` is per province, begun by the caller; `mark` is
// the list's own bit in it.
template <class Each, class Confirms, class OnConfirmed>
std::int32_t MarkConfirmed(Each each, std::size_t provinces, Stamped<std::uint8_t>& listed, std::uint8_t mark,
                           Confirms confirms, OnConfirmed onConfirmed, std::int64_t& unconfirmed);

// A value per index that reads as T{} unless set since the last Begin. One thread uses it.
template <typename T> class Stamped {
public:
    void Begin(std::size_t count) {
        if (++now_ == 0) {
            std::fill(epoch_.begin(), epoch_.end(), 0u);
            now_ = 1;
        }
        if (count > epoch_.size()) {
            epoch_.resize(count, 0u);
            value_.resize(count);
        }
        size_ = count;
    }
    T Get(int i) const noexcept {
        if (i < 0 || static_cast<std::size_t>(i) >= size_ || epoch_[static_cast<std::size_t>(i)] != now_) return T{};
        return value_[static_cast<std::size_t>(i)];
    }
    // Null for an index out of range.
    T* At(int i) noexcept {
        if (i < 0 || static_cast<std::size_t>(i) >= size_) return nullptr;
        const auto k = static_cast<std::size_t>(i);
        if (epoch_[k] != now_) {
            epoch_[k] = now_;
            value_[k] = T{};
        }
        return &value_[k];
    }
    std::size_t size() const noexcept { return size_; }

private:
    std::vector<std::uint32_t> epoch_;
    std::vector<T> value_;
    std::uint32_t now_ = 0;
    std::size_t size_ = 0;
};

template <class Each, class Confirms, class OnConfirmed>
std::int32_t MarkConfirmed(Each each, std::size_t provinces, Stamped<std::uint8_t>& listed, std::uint8_t mark,
                           Confirms confirms, OnConfirmed onConfirmed, std::int64_t& unconfirmed) {
    std::int32_t confirmed = 0;
    each([&](int id) {
        if (id < 0 || static_cast<std::size_t>(id) >= provinces) return;
        std::uint8_t* l = listed.At(id);
        if (l == nullptr || (*l & mark) != 0) return;  // a repeat in the list
        *l = static_cast<std::uint8_t>(*l | mark);
        if (!confirms(id)) {
            ++unconfirmed;
            return;
        }
        ++confirmed;
        onConfirmed(id);
    });
    return confirmed;
}

// For each province, the provinces that list it among their neighbours (every link, whatever its type: a
// superset of what 0xA1D330 accepts).
class Reverse {
public:
    void Build(std::size_t count, const std::vector<std::pair<int, int>>& links) {  // (from, to)
        start_.assign(count + 1, 0);
        for (const auto& l : links) {
            if (InRange(l.first, count) && InRange(l.second, count)) ++start_[static_cast<std::size_t>(l.second) + 1];
        }
        for (std::size_t i = 0; i < count; ++i) start_[i + 1] += start_[i];
        from_.assign(start_[count], 0);
        std::vector<std::uint32_t> fill(start_.begin(), start_.end() - 1);
        for (const auto& l : links) {
            if (InRange(l.first, count) && InRange(l.second, count)) from_[fill[static_cast<std::size_t>(l.second)]++] = l.first;
        }
    }
    template <class F> void Each(int province, F f) const {
        if (province < 0 || static_cast<std::size_t>(province) + 1 >= start_.size()) return;
        const auto k = static_cast<std::size_t>(province);
        for (std::uint32_t i = start_[k]; i < start_[k + 1]; ++i) f(from_[i]);
    }
    std::size_t provinces() const noexcept { return start_.empty() ? 0 : start_.size() - 1; }
    std::size_t links() const noexcept { return from_.size(); }

private:
    static bool InRange(int v, std::size_t count) noexcept { return v >= 0 && static_cast<std::size_t>(v) < count; }
    std::vector<std::uint32_t> start_;
    std::vector<int> from_;
};

// The provinces of each culture group (the key is the group pointer a culture holds at +0x88).
class Groups {
public:
    void Clear() { map_.clear(); }
    void Add(const void* group, int province) { map_[group].push_back(province); }
    const std::vector<int>* Find(const void* group) const {
        const auto it = map_.find(group);
        return it == map_.end() ? nullptr : &it->second;
    }
    std::size_t size() const noexcept { return map_.size(); }

private:
    std::unordered_map<const void*, std::vector<int>> map_;
};

// The first differing byte of two buffers, or -1.
inline std::ptrdiff_t FirstDifference(const unsigned char* a, const unsigned char* b, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) return static_cast<std::ptrdiff_t>(i);
    }
    return -1;
}

}  // namespace sb::knowledge_index
