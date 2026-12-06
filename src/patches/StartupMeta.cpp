// startup_meta: CMetaScriptTemplate argument and macro substitution in one pass. docs/startup.md.
//
// Scripted effects and triggers are templates: at every call site CMetaScriptTemplate::GenerateSource turns the
// template back into text with the call's arguments ($arg$) and macros ([[arg] ... ]) filled in, and the text is parsed
// again. ProcessSourceForArguments / ProcessSourceForMacros do it from the last placeholder back to the first, and for
// every placeholder rebuild the whole source (prefix + value + tail, each copied and strlen-cut once more): quadratic in
// the number of placeholders, ~1.2 s of the loading thread on GOG. The expander here builds the same text in one pass
// over the sorted, non-overlapping placeholders (third_party/nsyw, GPL-3.0) and hands it to the game's own
// std::string::assign. Anything unusual - placeholders out of order or outside the source, a NUL inside it - goes to the
// game's function, which then does (or throws) what it always did.
//
// Why the result is the same (B: the decompilation of both, the layout A: the assembly): going backwards, the game
// replaces [start, end) of placeholder i and leaves the text before start untouched; the earlier placeholders end
// before it, so their positions still hold. Argument value: the first argument with the placeholder's name, cut at its
// first NUL (the game copies it with strlen); a missing argument puts nothing. Macro: its text when "argument present"
// differs from _bIsInverse; a NUL inside the text is left to the game (its final strlen would cut there).
//
// Glue after EU4 Performance Accelerator's src/games/eu4/native/parser_accel.cpp (DetourMetaCond / DetourMetaParam),
// Copyright (c) 2026 EU4 Performance Accelerator Contributors, MIT (THIRD_PARTY_NOTICES.txt), on EU4Perf's hooks and
// signatures. startup_verify=1 runs the game's function too and logs any difference.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include "Game.h"
#include "Hook.h"
#include "Log.h"
#include "patches/Patches.h"
#include "sdk/clausewitz_kit/src/metascript_expander.h"

namespace perf::patches {
namespace {

namespace addr = game::addr;
using eng::abi::MsvcString;
using ckit::meta::MetaArgPair;
using ckit::meta::MetaCondEntry;
using ckit::meta::MetaParamEntry;

bool g_installed = false;
bool g_verify = false;

// CPdxArray<T, int>: T* data at +0x08, int size at +0x14 (A: ProcessSourceForArguments, r8/r9).
template <class T>
const T* arrData(const void* arr) { return *reinterpret_cast<const T* const*>(static_cast<const uint8_t*>(arr) + 0x08); }
int32_t arrSize(const void* arr) { return *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(arr) + 0x14); }

using AssignFn = MsvcString* (*)(MsvcString*, const char*, size_t);   // std::string::assign(const char*, size_t)
AssignFn g_assign = nullptr;

std::atomic<uint64_t> g_calls{0}, g_fast{0}, g_mismatch{0};

void bump(std::atomic<uint64_t>& a) { a.fetch_add(1, std::memory_order_relaxed); }

void check(const MsvcString* gameOut, const std::string& ours, const char* what) {
    if (gameOut->size == ours.size() && std::memcmp(gameOut->c_str(), ours.data(), ours.size()) == 0) return;
    if (g_mismatch.fetch_add(1, std::memory_order_relaxed) < 16)
        logf("startup_meta: %s DIFFERS (game %zu bytes, ours %zu)", what, gameOut->size, ours.size());
}

// (CMetaScriptTemplate* this, CString* source in/out, const CPdxArray<pair<CString,CString>>* args,
//  const CPdxArray<SArgumentData>* params)
void (*g_params)(const void*, MsvcString*, const void*, const void*) = nullptr;
void hkParams(const void* tmpl, MsvcString* src, const void* args, const void* params) {
    bump(g_calls);
    thread_local std::string buf;
    if (!src || !args || !params ||
        !ckit::meta::ExpandMetaParams(arrData<MetaParamEntry>(params), arrSize(params), src,
                                      arrData<MetaArgPair>(args), arrSize(args), buf)) {
        g_params(tmpl, src, args, params);
        return;
    }
    bump(g_fast);
    if (g_verify) {
        g_params(tmpl, src, args, params);
        check(src, buf, "arguments");
        return;
    }
    g_assign(src, buf.data(), buf.size());
}

// (CMetaScriptTemplate* this, CString* source in/out, const CPdxArray<pair<CString,CString>>* args); the macros are
// this->_Macros: SMacroData* at +0x78, int size at +0x84 (A).
void (*g_macros)(const void*, MsvcString*, const void*) = nullptr;
void hkMacros(const void* tmpl, MsvcString* src, const void* args) {
    bump(g_calls);
    thread_local std::string buf;
    const auto* t = static_cast<const uint8_t*>(tmpl);
    if (!tmpl || !src || !args ||
        !ckit::meta::ExpandMetaConditionals(*reinterpret_cast<const MetaCondEntry* const*>(t + 0x78),
                                            *reinterpret_cast<const int32_t*>(t + 0x84), src,
                                            arrData<MetaArgPair>(args), arrSize(args), buf)) {
        g_macros(tmpl, src, args);
        return;
    }
    bump(g_fast);
    if (g_verify) {
        g_macros(tmpl, src, args);
        check(src, buf, "macros");
        return;
    }
    g_assign(src, buf.data(), buf.size());
}

} // namespace

bool installStartupMeta(bool verify) {
    g_verify = verify;
    g_assign = reinterpret_cast<AssignFn>(game::rva(addr::StdString_Assign));
    bool ok = hook(addr::MetaScript_ProcessSourceForArguments, &hkParams, &g_params,
                   "CMetaScriptTemplate::ProcessSourceForArguments");
    ok &= hook(addr::MetaScript_ProcessSourceForMacros, &hkMacros, &g_macros, "CMetaScriptTemplate::ProcessSourceForMacros");
    g_installed = ok;
    return ok;
}

void reportStartupMeta() {
    if (!g_installed) return;
    logf("startup_meta: %llu substitutions, %llu in one pass%s, %llu differ%s",
         static_cast<unsigned long long>(g_calls.load()), static_cast<unsigned long long>(g_fast.load()),
         g_verify ? " (verified against the game's)" : "", static_cast<unsigned long long>(g_mismatch.load()),
         g_verify ? "" : " (not verified)");
}

} // namespace perf::patches
