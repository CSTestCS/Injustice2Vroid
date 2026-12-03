#include "GameAdapter.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Util.h"

namespace i2v {

namespace {

int64_t toInt(const Json& j, int64_t def = 0) {
    if (j.isNumber()) return int64_t(j.num());
    if (j.isString() && !j.str().empty()) {
        const std::string& s = j.str();
        bool neg = s[0] == '-';
        return (neg ? -1 : 1) * int64_t(std::strtoull(s.c_str() + (neg ? 1 : 0), nullptr, 0));
    }
    return def;
}

template <class T>
bool rd(uintptr_t addr, T& out) {
    if (addr < 0x10000) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), &out, sizeof(T), &got) && got == sizeof(T);
}

bool rdBytes(uintptr_t addr, void* out, size_t n) {
    if (addr < 0x10000 || n == 0) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), out, n, &got) && got == n;
}

const MemReader kReader = [](uint64_t a, void* out, size_t n) { return rdBytes(uintptr_t(a), out, n); };

std::string hex(uintptr_t v) {
    char b[32];
    snprintf(b, sizeof b, "0x%llX", (unsigned long long)v);
    return b;
}

// ---------------------------------------------------------------- code hooks
// A tiny detour used to learn object pointers that are not reachable from any
// global (the fight camera) and to run work on the game thread. The hooked
// function's first `stolen` bytes must be position-independent whole
// instructions; they are copied into the stub, which first calls
// hookCallback(rcx, slot) with the argument registers preserved.
struct CodeHook {
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uintptr_t* slot = nullptr;  // receives the hooked function's `this` (rcx)
};
std::vector<CodeHook> g_hooks;
std::atomic<GameAdapter*> g_adapter{nullptr};

void hookCallback(void* self, uintptr_t* slot) {
    *slot = uintptr_t(self);
    if (GameAdapter* a = g_adapter.load()) a->gameThreadTick();
}

uint8_t* allocNear(uintptr_t target, size_t size) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity;
    uintptr_t lo = target > 0x7FF00000 ? target - 0x7FF00000 : gran;
    uintptr_t hi = target + 0x7FF00000;
    for (uintptr_t a = (lo + gran - 1) / gran * gran; a < hi;) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(a), &mbi, sizeof mbi)) break;
        if (mbi.State == MEM_FREE) {
            void* p = VirtualAlloc(reinterpret_cast<LPVOID>(a), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (p) return static_cast<uint8_t*>(p);
        }
        uintptr_t next = uintptr_t(mbi.BaseAddress) + mbi.RegionSize;
        a = std::max(a + gran, (next + gran - 1) / gran * gran);
    }
    return nullptr;
}

uintptr_t* installHook(uintptr_t target, int stolen, std::string& err) {
    for (auto& h : g_hooks)
        if (h.target == target) return h.slot;  // already installed (config reload)
    if (stolen < 5 || stolen > 32) { err = "stolenBytes must be 5..32"; return nullptr; }
    uint8_t* stub = allocNear(target, 4096);
    if (!stub) { err = "no memory near the target"; return nullptr; }
    uint8_t* p = stub;
    auto emit = [&](std::initializer_list<uint8_t> b) { for (uint8_t x : b) *p++ = x; };
    auto emit64 = [&](uint64_t v) { std::memcpy(p, &v, 8); p += 8; };
    uintptr_t* slot = reinterpret_cast<uintptr_t*>(stub + 2048);
    *slot = 0;
    emit({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});   // push rcx, rdx, r8, r9
    emit({0x48, 0x83, 0xEC, 0x28});               // sub rsp, 28h (shadow space, 16-byte alignment)
    emit({0x48, 0xBA}); emit64(uint64_t(uintptr_t(slot)));                 // mov rdx, slot
    emit({0x48, 0xB8}); emit64(uint64_t(reinterpret_cast<uintptr_t>(&hookCallback)));  // mov rax, callback
    emit({0xFF, 0xD0});                           // call rax
    emit({0x48, 0x83, 0xC4, 0x28});               // add rsp, 28h
    emit({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});   // pop r9, r8, rdx, rcx
    std::memcpy(p, reinterpret_cast<const void*>(target), size_t(stolen));  // original instructions
    p += stolen;
    emit({0xFF, 0x25, 0, 0, 0, 0}); emit64(uint64_t(target + uintptr_t(stolen)));  // jmp back
    FlushInstructionCache(GetCurrentProcess(), stub, size_t(p - stub));

    int64_t rel = int64_t(uintptr_t(stub)) - int64_t(target + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) { err = "stub out of range"; return nullptr; }
    uint8_t jmp[5] = {0xE9};
    int32_t rel32 = int32_t(rel);
    std::memcpy(jmp + 1, &rel32, 4);
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<LPVOID>(target), 8, PAGE_EXECUTE_READWRITE, &old)) { err = "VirtualProtect failed"; return nullptr; }
    if (target % 8 == 0) {
        // Single atomic 8-byte store so no thread ever sees a half-written jump.
        uint64_t q;
        std::memcpy(&q, reinterpret_cast<const void*>(target), 8);
        std::memcpy(&q, jmp, 5);
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(target), LONG64(q));
    } else {
        std::memcpy(reinterpret_cast<void*>(target), jmp, 5);
    }
    VirtualProtect(reinterpret_cast<LPVOID>(target), 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPCVOID>(target), 5);
    g_hooks.push_back({target, stub, slot});
    return slot;
}

}  // namespace

bool parsePattern(const std::string& text, std::vector<int>& bytes) {
    bytes.clear();
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == ' ') { ++i; continue; }
        if (text[i] == '?') {
            bytes.push_back(-1);
            ++i;
            if (i < text.size() && text[i] == '?') ++i;
            continue;
        }
        if (i + 1 >= text.size()) return false;
        char h[3] = {text[i], text[i + 1], 0};
        char* end = nullptr;
        long v = std::strtol(h, &end, 16);
        if (end != h + 2) return false;
        bytes.push_back(int(v));
        i += 2;
    }
    return !bytes.empty();
}

uintptr_t findPattern(uintptr_t start, size_t size, const std::vector<int>& p) {
    if (p.empty() || size < p.size()) return 0;
    const uint8_t* mem = reinterpret_cast<const uint8_t*>(start);
    size_t n = p.size();
    // Scan only committed, readable pages.
    uintptr_t cur = start, end = start + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof mbi)) break;
        uintptr_t rs = std::max<uintptr_t>(cur, uintptr_t(mbi.BaseAddress));
        uintptr_t re = std::min<uintptr_t>(end, uintptr_t(mbi.BaseAddress) + mbi.RegionSize);
        const DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
        bool readable = mbi.State == MEM_COMMIT && (mbi.Protect & kReadable) && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (readable && re - rs >= n) {
            size_t first = 0;
            while (first < n && p[first] < 0) ++first;
            for (uintptr_t a = rs; a + n <= re; ++a) {
                if (first < n) {  // jump to the next occurrence of the first fixed byte
                    const void* hit = std::memchr(mem + (a - start) + first, p[first], size_t(re - a) - first - (n - first - 1));
                    if (!hit) break;
                    a = uintptr_t(static_cast<const uint8_t*>(hit) - first - mem) + start;
                }
                size_t k = 0;
                const uint8_t* m = mem + (a - start);
                for (; k < n; ++k)
                    if (p[k] >= 0 && m[k] != uint8_t(p[k])) break;
                if (k == n) return a;
            }
        }
        cur = uintptr_t(mbi.BaseAddress) + mbi.RegionSize;
    }
    return 0;
}

// Several entries share a pattern, and config reloads rescan: cache results (code does not move).
namespace {
std::mutex g_patternMutex;
std::map<std::string, uintptr_t> g_patternCache;

void collectPatterns(const Json& j, std::vector<std::string>& out) {
    if (j.isObject()) {
        for (auto& kv : j.members()) {
            if (kv.first == "pattern" && kv.second.isString() && !kv.second.str().empty()) out.push_back(kv.second.str());
            else collectPatterns(kv.second, out);
        }
    } else if (j.isArray()) {
        for (auto& v : j.items()) collectPatterns(v, out);
    }
}
}  // namespace

uintptr_t cachedPattern(const std::string& pat) {
    {
        std::lock_guard<std::mutex> lock(g_patternMutex);
        auto it = g_patternCache.find(pat);
        if (it != g_patternCache.end()) return it->second;
    }
    std::vector<int> bytes;
    if (!parsePattern(pat, bytes)) return 0;
    HMODULE exe = GetModuleHandleW(nullptr);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(uintptr_t(exe) + reinterpret_cast<const IMAGE_DOS_HEADER*>(exe)->e_lfanew);
    DWORD t0 = GetTickCount();
    uintptr_t m = findPattern(uintptr_t(exe), nt->OptionalHeader.SizeOfImage, bytes);
    logf("game: pattern %.24s... %s (%lu ms)", pat.c_str(), m ? "found" : "NOT found", GetTickCount() - t0);
    std::lock_guard<std::mutex> lock(g_patternMutex);
    g_patternCache[pat] = m;
    return m;
}

void GameAdapter::prescan(const Json& gameConfig) {
    std::vector<std::string> pats;
    collectPatterns(gameConfig, pats);
    for (auto& p : pats) cachedPattern(p);
}

GameAdapter::~GameAdapter() {
    GameAdapter* self = this;
    g_adapter.compare_exchange_strong(self, nullptr);
}

int64_t GameAdapter::off(const Json& j, int64_t def) const {
    if (j.isString() && j.str().rfind("const:", 0) == 0) {
        std::string s = j.str().substr(6);
        int64_t add = 0;
        size_t op = s.find_first_of("+-");
        if (op != std::string::npos) {
            add = int64_t(std::strtoull(s.c_str() + op + 1, nullptr, 0));
            if (s[op] == '-') add = -add;
            s = s.substr(0, op);
        }
        auto it = constants_.find(s);
        return it == constants_.end() ? def : it->second + add;
    }
    return toInt(j, def);
}

GameAdapter::Value GameAdapter::parseValue(const Json& j) const {
    Value v;
    if (!j.isObject()) return v;
    v.present = true;
    v.base = j["base"].str("player");
    for (auto& o : j["path"].items()) v.path.push_back(off(o));
    v.field = off(j["field"]);
    v.type = j["type"].str("i32");
    v.maxLen = j["maxLen"].i(64);
    v.bit = j["bit"].i(-1);
    if (j.has("subtractFrom")) { v.hasSubtract = true; v.subtractFrom = j["subtractFrom"].num(); }
    const Json& h = j["handle"];
    if (h.isObject()) {
        v.handle.present = true;
        v.handle.index = off(h["index"]);
        v.handle.serial = off(h["serial"]);
        v.handle.limit = off(h["limit"]);
        v.handle.table = h["table"].str();
    }
    return v;
}

void GameAdapter::configure(const Json& g) {
    std::lock_guard<std::mutex> lock(mutex_);
    g_adapter = this;
    cfg_ = g;
    configured_ = false;
    diag_.clear();
    globals_.clear();
    constants_.clear();
    hideWrites_.clear();
    refSearch_.clear();
    for (auto& p : probe_) p = Probe();
    for (auto& p : players_) p = PlayerState();
    HMODULE exe = GetModuleHandleW(nullptr);
    moduleBase_ = uintptr_t(exe);
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(moduleBase_ + dos->e_lfanew);
    moduleSize_ = nt->OptionalHeader.SizeOfImage;

    if (!g["enabled"].b(true)) { diag_.push_back("game adapter disabled in config.json"); return; }

    auto scan = [&](const std::string& pat, std::string& err) -> uintptr_t {
        std::vector<int> bytes;
        if (!parsePattern(pat, bytes)) { err = "bad pattern"; return 0; }
        uintptr_t m = cachedPattern(pat);
        if (!m) err = "pattern not found (game updated?)";
        return m;
    };

    // Constants: displacements read out of game code (survive patches that move fields).
    for (auto& kv : g["constants"].members()) {
        const Json& d = kv.second;
        std::string err;
        std::string text;
        if (d.isNumber() || d.isString()) {
            constants_[kv.first] = toInt(d);
            text = hex(uintptr_t(constants_[kv.first]));
        } else if (uintptr_t m = scan(d["pattern"].str(), err)) {
            uint8_t b[4] = {};
            int size = int(toInt(d["size"], 4));
            rdBytes(m + uintptr_t(toInt(d["offset"])), b, size_t(size));
            constants_[kv.first] = readDisplacement(b, size) + toInt(d["adjust"]);
            text = hex(uintptr_t(constants_[kv.first]));
        } else {
            text = err;
        }
        diag_.push_back("constant '" + kv.first + "': " + text);
        logf("game: constant %s -> %s", kv.first.c_str(), text.c_str());
    }

    for (auto& kv : g["globals"].members()) {
        Global gl;
        const Json& d = kv.second;
        if (d["hook"].isObject()) {
            const Json& h = d["hook"];
            if (uintptr_t m = scan(h["pattern"].str(), gl.error)) {
                uintptr_t fn = m + uintptr_t(toInt(h["offset"]));
                if (uintptr_t* slot = installHook(fn, int(toInt(h["stolenBytes"], 0)), gl.error)) gl.addr = uintptr_t(slot);
            }
        } else if (!d["pattern"].str().empty()) {
            if (uintptr_t m = scan(d["pattern"].str(), gl.error)) {
                int64_t relAt = toInt(d["ripOffset"], -1);
                if (relAt >= 0) {
                    int32_t rel = 0;
                    rd(m + uintptr_t(relAt), rel);
                    gl.addr = m + uintptr_t(toInt(d["instrSize"], relAt + 4)) + uintptr_t(intptr_t(rel));
                } else {
                    gl.addr = m;
                }
                gl.addr += uintptr_t(toInt(d["adjust"]));
            }
        } else if (d.has("moduleOffset") && toInt(d["moduleOffset"]) != 0) {
            gl.addr = moduleBase_ + uintptr_t(toInt(d["moduleOffset"]));
        } else {
            gl.error = "not configured";
        }
        globals_[kv.first] = gl;
        diag_.push_back("global '" + kv.first + "': " + (gl.addr ? hex(gl.addr) : gl.error));
        logf("game: global %s -> %s", kv.first.c_str(), gl.addr ? hex(gl.addr).c_str() : gl.error.c_str());
    }

    const Json& pi = g["playerInfo"];
    for (int s = 0; s < 2; ++s) playerInfo_[s] = parseValue(pi[size_t(s)]);
    const Json& pl = g["players"];
    for (int s = 0; s < 2; ++s) player_[s] = parseValue(pl[size_t(s)]);
    mesh_ = parseValue(g["meshComponent"]);
    charName_ = parseValue(g["characterName"]);
    const Json& m = g["mesh"];
    spaceBasesField_ = off(m.has("bones") ? m["bones"] : m["spaceBases"]);
    boneFormat_ = m["boneFormat"].str("atom32");
    atomStride_ = boneFormat_ == "atom44" ? 44 : boneFormat_ == "matrix64" ? 64 : 32;
    if (m.has("boneStride")) atomStride_ = int(off(m["boneStride"], atomStride_));
    boneSpace_ = m["boneSpace"].str("component");
    c2wAuto_ = m["componentToWorld"].str() == "auto";
    c2wField_ = c2wAuto_ ? 0 : off(m["componentToWorld"]);
    c2wScan_ = int(off(m["componentToWorldScan"], 0x800));
    c2wFormat_ = m["componentToWorldFormat"].str("matrix");
    skeletalMesh_ = parseValue(m["skeletalMesh"]);
    skeletalMesh_.base = "mesh";
    for (auto& w : m["hideWrites"].items()) {
        HideWrite hw;
        hw.field = off(w["field"]);
        hw.type = w["type"].str("u32");
        hw.orMask = uint32_t(toInt(w["or"], 0));
        hw.andMask = uint32_t(toInt(w["and"], 0xFFFFFFFF));
        hideWrites_.push_back(hw);
    }
    hideFn_ = 0;
    hideCallConfigured_ = false;
    const Json& hc = m["hideCall"];
    if (hc.isObject() && hc["enabled"].b(true) && !hc["pattern"].str().empty()) {
        hideCallConfigured_ = true;
        std::string err;
        hideFn_ = scan(hc["pattern"].str(), err);
        hideScale_ = float(hc["scale"].num(0.01));
        bool hooked = false;
        for (auto& kv : globals_) hooked |= kv.second.addr && g["globals"][kv.first]["hook"].isObject();
        if (!hooked) { hideFn_ = 0; err = "needs a hook global (runs on the game thread)"; }
        diag_.push_back("hide call: " + (hideFn_ ? hex(hideFn_) : err));
    }

    const Json& r = g["refSkeleton"];
    refAuto_ = r["auto"].b(false);
    refScan_ = int(off(r["scanBytes"], 0x800));
    for (auto& o : r["searchObjects"].items()) {
        Value v = parseValue(o);
        v.base = "mesh";
        refSearch_.push_back(v);
    }
    refSkelField_ = off(r["field"]);
    manualLayout_ = RefSkeletonLayout();
    manualLayout_.stride = int(off(r["stride"], 0));
    manualLayout_.name = int(off(r["name"], 0));
    manualLayout_.rotation = int(off(r["rotation"], 0));
    manualLayout_.position = int(off(r["position"], 0));
    manualLayout_.parent = int(off(r["parent"], 0));
    const Json& cj = r["conjugateNonRoot"];
    conjugateMode_ = cj.isString() ? cj.str() : (cj.b(false) ? "true" : "false");
    namesV_ = parseValue(g["names"]["array"]);
    nameEntryStringOff_ = int(off(g["names"]["entryStringOffset"], 0x10));
    nameEncoding_ = g["names"]["encoding"].str("auto");
    nameCache_.clear();
    const Json& rl = g["roundsLost"];
    for (int s = 0; s < 2; ++s) roundsLost_[s] = parseValue(rl[size_t(s)]);
    const Json& sp = g["speaking"];
    for (int s = 0; s < 2; ++s) speaking_[s] = parseValue(sp[size_t(s)]);
    inMatchV_ = parseValue(g["inMatch"]);
    const Json& cam = g["camera"];
    camera_v_ = parseValue(cam["object"]);
    camLocField_ = off(cam["location"]);
    camRotField_ = off(cam["rotation"]);
    camFovField_ = off(cam["fov"]);
    camRotType_ = cam["rotationType"].str("rotator_int");

    bool skeletonSource = refAuto_ || manualLayout_.stride > 0;
    configured_ = player_[0].present && mesh_.present && spaceBasesField_ != 0 && skeletonSource;
    if (!configured_)
        diag_.push_back("game memory layout is not configured - avatar can only be shown in the preview window "
                        "(see docs/REVERSE_ENGINEERING.md)");
}

bool GameAdapter::checkHandle(const HandleCheck& h, uintptr_t object) const {
    if (!h.present) return true;
    auto it = globals_.find(h.table);
    if (it == globals_.end() || !it->second.addr) return true;  // cannot check: trust the pointer
    uint32_t index = 0, serial = 0, entry = 0;
    if (!rd(object + uintptr_t(h.index), index) || !rd(object + uintptr_t(h.serial), serial)) return false;
    if (h.limit > 0 && index >= uint64_t(h.limit)) return false;
    if (!rd(it->second.addr + uintptr_t(index) * 4, entry)) return false;
    return entry == serial;
}

uintptr_t GameAdapter::resolveBase(const Value& v, int slot) const {
    if (v.base.rfind("global:", 0) == 0) {
        auto it = globals_.find(v.base.substr(7));
        return it == globals_.end() ? 0 : it->second.addr;
    }
    if (v.base == "playerinfo") {
        const Value& p = playerInfo_[slot & 1];
        return p.present ? resolveAddress(p, slot) : 0;
    }
    if (v.base == "player") {
        // Character object pointer for this slot.
        const Value& p = player_[slot & 1];
        if (!p.present) return 0;
        return resolveAddress(p, slot);
    }
    if (v.base == "mesh") return meshPtr_[slot & 1];
    if (v.base == "module") return moduleBase_;
    return 0;
}

// Follows the pointer path and returns the address of the final field.
// For the "players"/"meshComponent" entries the final field holds the object pointer,
// which is read when type == "ptr".
uintptr_t GameAdapter::resolveAddress(const Value& v, int slot) const {
    uintptr_t p = resolveBase(v, slot);
    if (!p) return 0;
    for (int64_t o : v.path) {
        uintptr_t next = 0;
        if (!rd(p + uintptr_t(o), next) || !next) return 0;
        p = next;
    }
    if (!checkHandle(v.handle, p)) return 0;
    uintptr_t addr = p + uintptr_t(v.field);
    if (v.type == "ptr") {
        uintptr_t obj = 0;
        if (!rd(addr, obj)) return 0;
        return obj;
    }
    return addr;
}

bool GameAdapter::readValueNumber(const Value& v, int slot, double& out) const {
    if (!v.present) return false;
    uintptr_t a = resolveAddress(v, slot);
    if (!a) return false;
    if (v.type == "u8") { uint8_t x; if (!rd(a, x)) return false; out = x; }
    else if (v.type == "i32") { int32_t x; if (!rd(a, x)) return false; out = x; }
    else if (v.type == "u32") { uint32_t x; if (!rd(a, x)) return false; out = x; }
    else if (v.type == "f32") { float x; if (!rd(a, x)) return false; out = x; }
    else return false;
    if (v.bit >= 0) out = (uint64_t(out) >> v.bit) & 1;
    if (v.hasSubtract) out = v.subtractFrom - out;
    return true;
}

std::string GameAdapter::fname(int32_t index, int32_t number) const {
    auto it = nameCache_.find(index);
    std::string base;
    if (it != nameCache_.end()) {
        base = it->second;
    } else {
        base.clear();
        uintptr_t arr = resolveAddress(namesV_, 0);
        uintptr_t data = 0;
        int32_t count = 0;
        if (arr && rd(arr, data) && rd(arr + 8, count) && index >= 0 && index < count) {
            uintptr_t entry = 0;
            if (rd(data + uintptr_t(index) * 8, entry) && entry) {
                bool wide = nameEncoding_ == "utf16";
                if (nameEncoding_ == "auto") {
                    int32_t flags = 0;
                    rd(entry, flags);
                    wide = flags & 1;
                }
                if (wide) {
                    wchar_t buf[128] = {};
                    rdBytes(entry + uintptr_t(nameEntryStringOff_), buf, sizeof buf - sizeof(wchar_t));
                    base = narrow(buf);
                } else {
                    char buf[256] = {};
                    rdBytes(entry + uintptr_t(nameEntryStringOff_), buf, sizeof buf - 1);
                    base = buf;
                }
                // Reject garbage: names are printable identifiers.
                for (char c : base)
                    if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) { base.clear(); break; }
            }
        }
        nameCache_[index] = base;
    }
    if (base.empty()) return std::string();
    return number > 0 ? base + "_" + std::to_string(number - 1) : base;
}

bool GameAdapter::readValueString(const Value& v, int slot, std::string& out) const {
    if (!v.present) return false;
    Value tmp = v;
    std::string t = v.type;
    if (t == "ptr_ascii" || t == "ptr_utf16") { tmp.type = "ptr"; t = t.substr(4); }
    else tmp.type = "raw";
    uintptr_t a = resolveAddress(tmp, slot);
    if (!a) return false;
    if (t == "fname") {
        int32_t idx = 0, num = 0;
        if (!rd(a, idx) || !rd(a + 4, num)) return false;
        out = fname(idx, num);
        return !out.empty();
    }
    if (t == "ascii") {
        std::string s(size_t(v.maxLen), '\0');
        if (!rdBytes(a, &s[0], s.size())) return false;
        out = s.c_str();
        return true;
    }
    if (t == "utf16") {
        std::wstring w(size_t(v.maxLen), L'\0');
        if (!rdBytes(a, &w[0], w.size() * sizeof(wchar_t))) return false;
        out = narrow(w.c_str());
        return true;
    }
    return false;
}

uintptr_t GameAdapter::skeletalMeshOf(uintptr_t mesh) const {
    if (!skeletalMesh_.present) return 0;
    uintptr_t p = mesh;
    for (int64_t o : skeletalMesh_.path) {
        uintptr_t n = 0;
        if (!rd(p + uintptr_t(o), n) || !n) return 0;
        p = n;
    }
    uintptr_t skm = 0;
    rd(p + uintptr_t(skeletalMesh_.field), skm);
    return skm;
}

bool GameAdapter::loadSkeleton(int slot, uintptr_t mesh, size_t atomCount, std::string& err) {
    Probe& pr = probe_[slot];
    pr = Probe();
    NameResolver names = [this](int32_t i, int32_t n) { return fname(i, n); };
    GameSkeleton sk;
    if (refAuto_) {
        std::vector<uint64_t> objs;
        for (const Value& v : refSearch_) objs.push_back(resolveAddress(v, slot));
        if (uintptr_t skm = skeletalMeshOf(mesh)) objs.push_back(skm);
        objs.push_back(mesh);
        std::string log;
        if (!probeRefSkeleton(kReader, objs, refScan_, int(atomCount), names, pr.layout, log)) {
            err = "reference skeleton not found (" + std::to_string(atomCount) + " bones; check names/refSkeleton)";
            return false;
        }
        for (size_t i = 0; i < objs.size(); ++i)
            if (objs[i] == pr.layout.object) pr.searchIndex = int(i);
        logf("game: P%d %s (object #%d %s)", slot + 1, log.c_str(), pr.searchIndex, hex(uintptr_t(pr.layout.object)).c_str());
    } else {
        pr.layout = manualLayout_;
        pr.layout.ok = true;
        pr.layout.object = skeletalMeshOf(mesh);
        pr.layout.arrayField = refSkelField_;
        if (!pr.layout.object) { err = "no SkeletalMesh pointer"; return false; }
    }
    pr.layout.conjugateNonRoot = false;
    if (!readRefSkeleton(kReader, pr.layout, names, sk, pr.restLocal, err)) return false;
    if (conjugateMode_ == "auto") {
        // Prefer the engine's own bind matrices; fall back to "head above feet", then to the UE3 default.
        std::vector<uint64_t> objs{pr.layout.object};
        if (uintptr_t skm = skeletalMeshOf(mesh)) objs.push_back(skm);
        for (const Value& v : refSearch_) objs.push_back(resolveAddress(v, slot));
        std::vector<Xform> bind;
        std::string log;
        bool decided = probeBindPose(kReader, objs, refScan_, int(sk.names.size()), bind, log) &&
                       conjugateFromBindPose(sk.parents, pr.restLocal, bind, pr.refConj);
        if (!decided) pr.refConj = detectConjugateNonRoot(sk.parents, pr.restLocal, sk.names, Vec3{0, 0, 1});
        logf("game: P%d %s; RefSkeleton rotations %s (%s)", slot + 1, log.c_str(), pr.refConj ? "conjugated" : "as stored",
             decided ? "from bind pose" : "heuristic");
    } else {
        pr.refConj = conjugateMode_ == "true";
    }
    buildRestGlobals(sk.parents, pr.restLocal, pr.refConj, sk.restGlobal);
    for (size_t i = 0; i < sk.names.size(); ++i)
        if (sk.names[i].empty()) sk.names[i] = "bone" + std::to_string(i);
    players_[slot].skeleton = sk;
    return true;
}

bool GameAdapter::readAtoms(uintptr_t mesh, std::vector<Xform>& out) const {
    uintptr_t data = 0;
    int32_t count = 0;
    if (!rd(mesh + uintptr_t(spaceBasesField_), data) || !rd(mesh + uintptr_t(spaceBasesField_) + 8, count) || !data) return false;
    if (count <= 0 || count > 1024) return false;
    size_t n = size_t(count);
    std::vector<uint8_t> raw(n * size_t(atomStride_));
    if (!rdBytes(data, raw.data(), raw.size())) return false;
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* b = raw.data() + i * size_t(atomStride_);
        float f[16];
        if (boneFormat_ == "matrix64") {
            std::memcpy(f, b, 64);
            Mat4 M;  // Unreal FMatrix is row-vector: transpose into column convention
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) M.m[c][r] = f[r * 4 + c];
            out[i] = Xform(quatFromMatrix(M), M.translation());
        } else {  // atom32 / atom44: FQuat(16) + FVector(12) + ...
            std::memcpy(f, b, 28);
            out[i] = Xform(Quat{f[0], f[1], f[2], f[3]}.normalized(), {f[4], f[5], f[6]});
        }
    }
    return true;
}

bool GameAdapter::readComponentToWorld(int slot, uintptr_t mesh, Mat4& out) {
    Probe& pr = probe_[slot];
    int64_t field = c2wField_;
    if (c2wAuto_) {
        if (pr.c2wMesh != mesh) {
            pr.c2wMesh = mesh;
            pr.c2wField = -1;
            int64_t f = 0;
            if (probeLocalToWorld(kReader, mesh, c2wScan_, f)) {
                pr.c2wField = f;
                logf("game: P%d component-to-world matrix found at mesh +%s", slot + 1, hex(uintptr_t(f)).c_str());
            }
        }
        if (pr.c2wField < 0) return false;
        field = pr.c2wField;
    }
    Mat4 M;
    if (c2wFormat_ == "matrix") {
        float m[16];
        if (!rdBytes(mesh + uintptr_t(field), m, sizeof m)) return false;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) M.m[c][r] = m[r * 4 + c];
    } else {  // "transform": FQuat + FVector (+ scale)
        float t[7];
        if (!rdBytes(mesh + uintptr_t(field), t, sizeof t)) return false;
        M = Mat4::trs({t[4], t[5], t[6]}, Quat{t[0], t[1], t[2], t[3]}.normalized(), {1, 1, 1});
    }
    // Remove scale: the avatar has its own size, and the mod may shrink the original character to hide it.
    for (int c = 0; c < 3; ++c) {
        float l = std::sqrt(M.m[0][c] * M.m[0][c] + M.m[1][c] * M.m[1][c] + M.m[2][c] * M.m[2][c]);
        if (l < 1e-6f) return false;
        for (int r = 0; r < 3; ++r) M.m[r][c] /= l;
    }
    out = M;
    return true;
}

void GameAdapter::update() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!configured_) return;
    std::vector<std::string> d;
    for (auto& kv : constants_) d.push_back("constant '" + kv.first + "': " + hex(uintptr_t(kv.second)));
    for (auto& kv : globals_) d.push_back("global '" + kv.first + "': " + (kv.second.addr ? hex(kv.second.addr) : kv.second.error));
    if (hideCallConfigured_) d.push_back("hide call: " + (hideFn_ ? hex(hideFn_) : std::string("unavailable")));

    double v;
    inMatchKnown_ = readValueNumber(inMatchV_, 0, v);
    inMatch_ = inMatchKnown_ ? v != 0 : true;

    for (int s = 0; s < 2; ++s) {
        PlayerState& ps = players_[s];
        Probe& pr = probe_[s];
        uintptr_t obj = resolveAddress(player_[s], s);
        Value mv = mesh_;
        mv.base = "player";
        uintptr_t mesh = obj ? resolveAddress(mv, s) : 0;
        meshPtr_[s] = mesh;
        std::string label = "P" + std::to_string(s + 1) + ": ";
        if (!obj || !mesh) {
            ps.valid = false;
            d.push_back(label + (obj ? "mesh component not found" : "character not found"));
            continue;
        }
        std::string name;
        if (charName_.present && readValueString(charName_, s, name)) ps.character = name;
        std::vector<Xform> atoms;
        if (!readAtoms(mesh, atoms)) {
            ps.valid = false;
            d.push_back(label + "bone transforms unreadable");
            continue;
        }
        uintptr_t key = (mesh << 1) ^ skeletalMeshOf(mesh) ^ atoms.size();
        if (key != ps.meshKey || ps.skeleton.names.empty()) {
            std::string err;
            if (loadSkeleton(s, mesh, atoms.size(), err)) {
                ps.meshKey = key;
                logf("game: P%d character '%s' skeleton with %zu bones", s + 1, ps.character.c_str(), ps.skeleton.names.size());
            } else {
                ps.valid = false;
                ps.skeleton = GameSkeleton();
                d.push_back(label + err);
                continue;
            }
        }
        size_t nb = ps.skeleton.names.size();
        if (atoms.size() < nb) {
            ps.valid = false;
            d.push_back(label + "bone count mismatch");
            continue;
        }
        atoms.resize(nb);
        if (pr.space < 0) {
            pr.space = boneSpace_ == "local" ? 1 : boneSpace_ == "component" ? 0 : (atomsLookLocal(atoms, pr.restLocal, ps.skeleton) ? 1 : 0);
            pr.atomConj = pr.refConj != atomsConjugatedVsRef(atoms, pr.restLocal);
            logf("game: P%d bone atoms are %s space%s", s + 1, pr.space ? "local" : "component",
                 pr.space && pr.atomConj ? " (conjugated rotations)" : "");
        }
        if (pr.space == 1) localToComponent(ps.skeleton.parents, pr.atomConj, atoms);
        // The mod may have shrunk the original character to hide it: undo that in the pose we read.
        float ratio = poseScaleRatio(atoms, ps.skeleton);
        if (ratio > 1e-4f && ratio < 0.5f) scalePose(atoms, 1.0f / ratio);
        ps.pose = atoms;
        bool c2wOk = readComponentToWorld(s, mesh, ps.componentToWorld);
        if (!c2wOk) ps.componentToWorld = Mat4::identity();
        ps.roundsKnown = readValueNumber(roundsLost_[s], s, v);
        ps.roundsLost = ps.roundsKnown ? int(std::lround(v)) : 0;
        ps.speaking = readValueNumber(speaking_[s], s, v) ? (v != 0 ? 1 : 0) : -1;
        ps.valid = true;
        char info[160];
        snprintf(info, sizeof info, "%s atoms, skeleton stride %d, %s", pr.space ? "local" : "component", pr.layout.stride,
                 c2wOk ? "world transform ok" : "world transform NOT found (identity)");
        ps.layoutInfo = info;
        d.push_back(label + "'" + ps.character + "' " + std::to_string(nb) + " bones, " + info +
                    (ps.roundsKnown ? ", rounds lost " + std::to_string(ps.roundsLost) : ", rounds unknown") +
                    (ps.speaking < 0 ? "" : ps.speaking ? ", speaking" : ""));
    }

    camera_.valid = false;
    if (camera_v_.present) {
        Value cv = camera_v_;
        cv.type = "ptr";
        uintptr_t cam = resolveAddress(cv, 0);
        float loc[3];
        if (cam && rdBytes(cam + uintptr_t(camLocField_), loc, sizeof loc) && std::isfinite(loc[0])) {
            camera_.location = {loc[0], loc[1], loc[2]};
            if (camRotType_ == "rotator_int") {
                int32_t r[3];
                if (rdBytes(cam + uintptr_t(camRotField_), r, sizeof r)) {
                    camera_.pitch = r[0] * 360.0f / 65536.0f;
                    camera_.yaw = r[1] * 360.0f / 65536.0f;
                    camera_.roll = r[2] * 360.0f / 65536.0f;
                }
            } else {
                float r[3];
                if (rdBytes(cam + uintptr_t(camRotField_), r, sizeof r)) { camera_.pitch = r[0]; camera_.yaw = r[1]; camera_.roll = r[2]; }
            }
            float fov = 0;
            if (camFovField_ && rd(cam + uintptr_t(camFovField_), fov) && fov > 1 && fov < 170) camera_.fovDeg = fov;
            camera_.valid = true;
        }
    }
    d.push_back(std::string("camera: ") + (camera_.valid ? "ok" : "not found (it is captured once the fight camera moves)"));
    d.push_back(std::string("match state: ") + (inMatchKnown_ ? (inMatch_ ? "in match" : "not in match") : "unknown"));
    diag_ = d;
}

void GameAdapter::gameThreadTick() {
    if (!hideFn_) return;
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    using SetScaleFn = void (*)(void* obj, const float* scale);
    auto fn = reinterpret_cast<SetScaleFn>(hideFn_);
    for (int s = 0; s < 2; ++s) {
        int state = hideState_[s].load();
        if (state == 0) continue;
        // Re-resolve on this thread: only touch an object that is still the player's character.
        uintptr_t obj = resolveAddress(player_[s], s);
        if (!obj || obj != hideObj_[s].load()) {
            if (state == 2) hideState_[s] = 0;
            continue;
        }
        float sc = state == 1 ? hideScale_ : 1.0f;
        float v[3] = {sc, sc, sc};
        fn(reinterpret_cast<void*>(obj), v);
        if (state == 2) hideState_[s] = 0;
    }
}

void GameAdapter::setOriginalHidden(int slot, bool hidden) {
    slot &= 1;
    if (hideFn_) {
        uintptr_t obj = 0;
        if (hidden) {
            std::lock_guard<std::mutex> lock(mutex_);
            obj = resolveAddress(player_[slot], slot);
        }
        if (hidden && obj) {
            hideObj_[slot] = obj;
            hideState_[slot] = 1;
        } else if (hideState_[slot].load() == 1) {
            hideState_[slot] = 2;  // restore normal scale once, on the game thread
        }
    }
    if (hidden) {
        uintptr_t mesh = meshPtr_[slot];
        if (!mesh || hideWrites_.empty()) return;
        auto& saved = hiddenSaved_[slot];
        // A different mesh component (character changed): forget the old values, never write to stale memory.
        if (!saved.empty() && saved[0].addr != mesh + uintptr_t(hideWrites_[0].field)) saved.clear();
        for (auto& w : hideWrites_) {
            uintptr_t a = mesh + uintptr_t(w.field);
            int size = w.type == "u8" ? 1 : 4;
            uint32_t cur = 0;
            if (!rdBytes(a, &cur, size_t(size))) continue;
            const Saved* orig = nullptr;
            for (auto& sv : saved) if (sv.addr == a) orig = &sv;
            if (!orig) { saved.push_back({a, cur, size}); orig = &saved.back(); }
            uint32_t nv = (orig->value & w.andMask) | w.orMask;
            if (size == 1) nv &= 0xFF;
            if (nv != cur) {
                SIZE_T wr = 0;
                WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<LPVOID>(a), &nv, SIZE_T(size), &wr);
            }
        }
    } else {
        auto it = hiddenSaved_.find(slot);
        if (it == hiddenSaved_.end()) return;
        for (auto& s : it->second) {
            SIZE_T wr = 0;
            WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<LPVOID>(s.addr), &s.value, SIZE_T(s.size), &wr);
        }
        hiddenSaved_.erase(it);
    }
}

void GameAdapter::restoreAll() {
    setOriginalHidden(0, false);
    setOriginalHidden(1, false);
}

void GameAdapter::dumpBones() const {
    for (int s = 0; s < 2; ++s) {
        const PlayerState& p = players_[s];
        logf("bones of P%d '%s' (%zu):", s + 1, p.character.c_str(), p.skeleton.names.size());
        for (size_t i = 0; i < p.skeleton.names.size(); ++i) {
            const Vec3& t = p.skeleton.restGlobal[i].t;
            logf("  [%3zu] %-32s parent %3d  rest (%.1f, %.1f, %.1f)", i, p.skeleton.names[i].c_str(), p.skeleton.parents[i], t.x, t.y, t.z);
        }
    }
}

}  // namespace i2v
