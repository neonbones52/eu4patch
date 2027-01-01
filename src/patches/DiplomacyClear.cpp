// A fix of the game's own bug, always on (no key; docs/PATCHES.md): a crash when a session ends, e.g. on loading a
// save, if an overlord subsidises its subject (GitHub issue #4).
//
// CDiplomacy::Clear (A: 0x1404E0C60) goes through each country's list of relations. It takes a node's relation and the
// next node, calls the relation's OnDisable, which takes the relation out of the list and frees its node, and deletes
// the relation. But CDependency::OnDisable (A: 0x140A608C0) also disables the pair's trade power transfer and subsidies.
// When such a relation stands right after the dependency, the next node has just been freed, and Clear goes on from it.
// The Windows heap leaves the old contents there, so the game gets away with it; mimalloc writes its free list into the
// first 8 bytes, where the relation was: a call through garbage.
//
// The patch empties the lists before the game's Clear does, always going on from the list's first node, and leaves the
// rest (freeing the lists, sizing them anew) to the game. A relation disabled by its neighbour is no longer in the list
// and is not deleted: about 64 bytes each, a few per session. The game's Clear also masks the random log meanwhile, a
// debugging aid that is off in normal play.
#include <windows.h>

#include <cstddef>
#include <cstdint>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {
namespace {

// A: CDiplomacy::Clear, AddActive 0x1404E11C0, RemActive 0x1404E1440
struct Node {
    void** relation;   // CRelation*: its vtable first
    Node *previous, *next;
};
struct List {
    Node *first, *last;
    int32_t size;
    bool locked;   // RemActive then only marks the node; not seen during Clear
};
static_assert(sizeof(List) == 0x18 && offsetof(List, locked) == 0x14);
constexpr uint32_t kLists = 0x10, kListsEnd = 0x18;   // CDiplomacy: a vector of lists by the first country's tag index
constexpr int kDelete = 0, kOnDisable = 0x60 / 8;     // CRelation's vtable: the deleting destructor; OnDisable()

int empty(List& list) {
    int disabledByNeighbour = 0;
    for (;;) {
        Node* node = list.first;
        while (node && !node->relation) node = node->next;
        if (!node) return disabledByNeighbour;
        void** relation = node->relation;
        void** vtable = *reinterpret_cast<void***>(relation);
        const Node* next = node->next;
        reinterpret_cast<void (*)(void*)>(vtable[kOnDisable])(relation);
        bool nextStays = !next;
        for (Node* n = list.first; n; n = n->next) {
            if (n->relation == relation) n->relation = nullptr;   // not taken out: never again, and the loop ends
            nextStays |= n == next;
        }
        disabledByNeighbour += !nextStays;
        vtable = *reinterpret_cast<void***>(relation);
        reinterpret_cast<void* (*)(void*, unsigned)>(vtable[kDelete])(relation, 1);
    }
}

void (*g_clear)(void*) = nullptr;
void hkClear(void* diplomacy) {
    List* list = game::field<List*>(diplomacy, kLists);
    List* const end = game::field<List*>(diplomacy, kListsEnd);
    int n = 0;
    for (; list < end; ++list) n += empty(*list);
    if (n) logf("relations_clear: %d freed list nodes the game would have gone on from", n);
    g_clear(diplomacy);
}

} // namespace

bool installDiplomacyClearFix() {
    if (!game::addr::Diplomacy_Clear) {
        logf("fix relations_clear: this build has not got its address, the game's own CDiplomacy::Clear stays");
        return true;
    }
    logf("fix relations_clear: on (always)");
    return hook(game::addr::Diplomacy_Clear, &hkClear, &g_clear, "CDiplomacy::Clear");
}

} // namespace perf::patches
