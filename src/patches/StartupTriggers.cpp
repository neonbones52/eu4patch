// startup_triggers: the profile-guided rank of every trigger without rebuilding its whole tree. docs/startup.md.
//
// After the databases are read, InitGame asks CTriggerOptimizer::GetProfileGuidedRank for every trigger in the trigger
// database (nested ones included, then the scripted triggers) and stores it in CTrigger::_nProfileGuidedRank. For each
// call the game builds an STriggerNode copy of the trigger's whole subtree - one operator new per node, children in an
// unordered_set that drops duplicates - only to look it up in the optimizer's _Profile (unordered_map<STriggerNode,
// uint64>, 6870 entries read from the trigger optimization profile) and to return the rank found, or 0. A subtree is
// rebuilt once for each of its ancestors: ~10% of the loading thread (hs_104b).
//
// The patch gives each distinct tree a number, bottom up and once per CTrigger: the number of (token, the sorted set of
// its children's numbers). Two trees have the same number exactly when the game's STriggerNode::operator== holds
// (A: 0x140B9B1B0 - same token, as many children, every child of one found, by the same ==, among the other's) - the
// game's hash (the token sum of the tree) agrees with it, so the game finds an entry exactly when it is ==. The
// profile's keys get their numbers the same way, from the STriggerNode trees in _Profile (with their children as they
// are; a key with a repeated child could never be == to a trigger's tree, and gets a number no trigger gets). The rank
// is the profile entry's with the trigger's number, else 0.
//
// Only while loading (until the picture verifier ends, patches/Startup.cpp): the numbers are kept by CTrigger address,
// and triggers are not changed or freed between the rank calls of the InitGame loops. startup_verify=1 asks the game
// too and logs any difference. Layout (A: STriggerNode ctor 0x140B9A910, GetProfileGuidedRank 0x140B99C90):
//   CTrigger: children CTrigger** +0x08, their count int +0x14, _nToken int +0x50.
//   STriggerNode: _Token int +0x00, _Children unordered_set +0x08 (its list head +0x10; list node: child +0x10).
//   CTriggerOptimizer: _Profile unordered_map +0x48 (list head +0x50, size +0x58; list node: key STriggerNode +0x10,
//   rank uint64 +0x58).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;

template <class T>
T at(const void* p, uint32_t off) { return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(p) + off); }


uint64_t mix(uint64_t h) {
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    return h;
}

// Numbers for keys (token, sorted child numbers): open addressing over keys kept back to back in one buffer.
struct Interner {
    struct Slot {
        uint64_t hash;
        uint32_t off, len;
        int64_t id = -1;
    };
    std::vector<int64_t> keys;
    std::vector<Slot> slots = std::vector<Slot>(1u << 16);
    size_t count = 0;

    int64_t get(const int64_t* k, uint32_t n) {
        uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
        for (uint32_t i = 0; i < n; ++i) h = mix(h ^ static_cast<uint64_t>(k[i]));
        if ((count + 1) * 2 > slots.size()) grow();
        for (size_t i = h & (slots.size() - 1);; i = (i + 1) & (slots.size() - 1)) {
            Slot& s = slots[i];
            if (s.id < 0) {
                s = {h, static_cast<uint32_t>(keys.size()), n, static_cast<int64_t>(count++)};
                keys.insert(keys.end(), k, k + n);
                return s.id;
            }
            if (s.hash == h && s.len == n && std::equal(k, k + n, keys.data() + s.off)) return s.id;
        }
    }
    void grow() {
        std::vector<Slot> old(slots.size() * 2);
        old.swap(slots);
        for (const Slot& s : old)
            if (s.id >= 0)
                for (size_t i = s.hash & (slots.size() - 1);; i = (i + 1) & (slots.size() - 1))
                    if (slots[i].id < 0) {
                        slots[i] = s;
                        break;
                    }
    }
};

// CTrigger* -> number, open addressing (only for triggers with children: a leaf's number is its token's).
struct PtrMap {
    struct Slot {
        const void* key = nullptr;
        int64_t id = 0;
    };
    std::vector<Slot> slots = std::vector<Slot>(1u << 16);
    size_t count = 0;

    Slot* find(const void* p) {
        for (size_t i = mix(reinterpret_cast<uintptr_t>(p)) & (slots.size() - 1);; i = (i + 1) & (slots.size() - 1))
            if (slots[i].key == p || slots[i].key == nullptr) return &slots[i];
    }
    void put(const void* p, int64_t id) {
        if ((count + 1) * 2 > slots.size()) {
            std::vector<Slot> old(slots.size() * 2);
            old.swap(slots);
            for (const Slot& s : old)
                if (s.key) *find(s.key) = s;
        }
        Slot* s = find(p);
        if (!s->key) ++count;
        *s = {p, id};
    }
};

// All state is used by the loading thread only (InitGame).
Interner* g_ids = nullptr;
PtrMap* g_triggerIds = nullptr;
std::unordered_map<int64_t, uint64_t> g_rankById;   // profile: number -> rank
std::vector<int64_t> g_scratch;                      // keys being built, a stack of them during the recursion
const void* g_profileOf = nullptr;
uint64_t g_profileSize = 0;

std::atomic<bool> g_active{false};
bool g_installed = false;
bool g_verify = false;
uint64_t g_calls = 0, g_ranked = 0, g_mismatch = 0;

uint64_t (*g_rank)(void*, void*) = nullptr;

// Sorts the key's children (from base + 1 on), drops repeats if asked, numbers it and pops it off the scratch stack.
int64_t finish(size_t base, bool unique) {
    auto first = g_scratch.begin() + static_cast<ptrdiff_t>(base) + 1;
    std::sort(first, g_scratch.end());
    if (unique) g_scratch.erase(std::unique(first, g_scratch.end()), g_scratch.end());
    const int64_t id = g_ids->get(g_scratch.data() + base, static_cast<uint32_t>(g_scratch.size() - base));
    g_scratch.resize(base);
    return id;
}

// A profile key: an STriggerNode tree, children as they are in its set.
int64_t nodeId(const void* node) {
    const size_t base = g_scratch.size();
    g_scratch.push_back(at<int32_t>(node, 0x00));
    const void* head = at<const void*>(node, 0x10);
    for (const void* ln = at<const void*>(head, 0x00); ln != head; ln = at<const void*>(ln, 0x00)) {
        const int64_t c = nodeId(at<const void*>(ln, 0x10));
        g_scratch.push_back(c);
    }
    return finish(base, false);
}

// A trigger: its children's trees as the game's set keeps them, i.e. without repeats.
int64_t triggerId(const void* trigger) {
    const int32_t n = at<int32_t>(trigger, 0x14);
    if (n <= 0) {
        const int64_t leaf = at<int32_t>(trigger, 0x50);
        return g_ids->get(&leaf, 1);
    }
    PtrMap::Slot* s = g_triggerIds->find(trigger);
    if (s->key) return s->id;
    const size_t base = g_scratch.size();
    g_scratch.push_back(at<int32_t>(trigger, 0x50));
    const void* const* kids = at<const void* const*>(trigger, 0x08);
    for (int32_t i = 0; i < n; ++i) {
        const int64_t c = triggerId(kids[i]);
        g_scratch.push_back(c);
    }
    const int64_t id = finish(base, true);
    g_triggerIds->put(trigger, id);
    return id;
}

void loadProfile(const void* optimizer) {
    if (!g_ids) {
        g_ids = new Interner;
        g_triggerIds = new PtrMap;
    }
    g_rankById.clear();
    const void* head = at<const void*>(optimizer, 0x50);
    for (const void* ln = at<const void*>(head, 0x00); ln != head; ln = at<const void*>(ln, 0x00))
        g_rankById.emplace(nodeId(static_cast<const uint8_t*>(ln) + 0x10), at<uint64_t>(ln, 0x58));
    g_profileOf = optimizer;
    g_profileSize = at<uint64_t>(optimizer, 0x58);
}

// uint64 CTriggerOptimizer::GetProfileGuidedRank(this, CTrigger*)
uint64_t hkRank(void* optimizer, void* trigger) {
    if (!g_active.load(std::memory_order_acquire) || !optimizer || !trigger) return g_rank(optimizer, trigger);
    if (optimizer != g_profileOf || at<uint64_t>(optimizer, 0x58) != g_profileSize) loadProfile(optimizer);
    ++g_calls;
    const auto it = g_rankById.find(triggerId(trigger));
    const uint64_t mine = it == g_rankById.end() ? 0 : it->second;
    if (mine != 0) ++g_ranked;
    if (g_verify) {
        const uint64_t game = g_rank(optimizer, trigger);
        if (game != mine && g_mismatch++ < 16)
            logf("startup_triggers: rank DIFFERS, game %llu, ours %llu", static_cast<unsigned long long>(game),
                 static_cast<unsigned long long>(mine));
        return game;
    }
    return mine;
}

} // namespace

bool installStartupTriggers(bool verify) {
    g_verify = verify;
    g_active.store(true, std::memory_order_release);
    g_installed = hook(addr::TriggerOptimizer_GetProfileGuidedRank, &hkRank, &g_rank,
                       "CTriggerOptimizer::GetProfileGuidedRank");
    return g_installed;
}

// Loading is done: later calls (none are known) go to the game; the tables are freed.
void endStartupTriggers() {
    if (!g_installed) return;
    g_active.store(false, std::memory_order_release);
    logf("startup_triggers: %llu ranks, %llu found in the profile (%zu entries), %zu distinct trees, %zu triggers with "
         "children; %llu differ%s",
         static_cast<unsigned long long>(g_calls), static_cast<unsigned long long>(g_ranked), g_rankById.size(),
         g_ids ? g_ids->count : 0, g_triggerIds ? g_triggerIds->count : 0, static_cast<unsigned long long>(g_mismatch),
         g_verify ? " (verified against the game's)" : " (not verified)");
    delete g_ids;
    delete g_triggerIds;
    g_ids = nullptr;
    g_triggerIds = nullptr;
    decltype(g_rankById)().swap(g_rankById);
    decltype(g_scratch)().swap(g_scratch);
    g_profileOf = nullptr;
}

} // namespace perf::patches
