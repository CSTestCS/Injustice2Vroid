#include "GameAdapter.h"

#include <windows.h>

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

std::string hex(uintptr_t v) {
    char b[32];
    snprintf(b, sizeof b, "0x%llX", (unsigned long long)v);
    return b;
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
        bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mbi.Protect != 0;
        if (readable && re - rs >= n) {
            for (uintptr_t a = rs; a + n <= re; ++a) {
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

GameAdapter::Value GameAdapter::parseValue(const Json& j) {
    Value v;
    if (!j.isObject()) return v;
    v.present = true;
    v.base = j["base"].str("player");
    for (auto& o : j["path"].items()) v.path.push_back(toInt(o));
    v.field = toInt(j["field"]);
    v.type = j["type"].str("i32");
    v.maxLen = j["maxLen"].i(64);
    v.bit = j["bit"].i(-1);
    if (j.has("subtractFrom")) { v.hasSubtract = true; v.subtractFrom = j["subtractFrom"].num(); }
    return v;
}

void GameAdapter::configure(const Json& g) {
    cfg_ = g;
    configured_ = false;
    diag_.clear();
    globals_.clear();
    HMODULE exe = GetModuleHandleW(nullptr);
    moduleBase_ = uintptr_t(exe);
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(moduleBase_ + dos->e_lfanew);
    moduleSize_ = nt->OptionalHeader.SizeOfImage;

    if (!g["enabled"].b(true)) { diag_.push_back("game adapter disabled in config.json"); return; }

    for (auto& kv : g["globals"].members()) {
        Global gl;
        const Json& d = kv.second;
        std::string pat = d["pattern"].str();
        if (!pat.empty()) {
            std::vector<int> bytes;
            if (!parsePattern(pat, bytes)) {
                gl.error = "bad pattern";
            } else if (uintptr_t m = findPattern(moduleBase_, moduleSize_, bytes)) {
                int64_t relAt = toInt(d["ripOffset"], -1);
                if (relAt >= 0) {
                    int32_t rel = 0;
                    rd(m + uintptr_t(relAt), rel);
                    gl.addr = m + uintptr_t(toInt(d["instrSize"], relAt + 4)) + uintptr_t(intptr_t(rel));
                } else {
                    gl.addr = m;
                }
                gl.addr += uintptr_t(toInt(d["adjust"]));
            } else {
                gl.error = "pattern not found (game updated?)";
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

    const Json& pl = g["players"];
    for (int s = 0; s < 2; ++s) player_[s] = parseValue(pl[size_t(s)]);
    mesh_ = parseValue(g["meshComponent"]);
    charName_ = parseValue(g["characterName"]);
    const Json& m = g["mesh"];
    spaceBasesField_ = toInt(m["spaceBases"]);
    boneFormat_ = m["boneFormat"].str("atom32");
    c2wField_ = toInt(m["componentToWorld"]);
    c2wFormat_ = m["componentToWorldFormat"].str("matrix");
    skeletalMesh_ = parseValue(m["skeletalMesh"]);
    skeletalMesh_.base = "mesh";
    for (auto& w : m["hideWrites"].items()) {
        HideWrite hw;
        hw.field = toInt(w["field"]);
        hw.type = w["type"].str("u32");
        hw.orMask = uint32_t(toInt(w["or"], 0));
        hw.andMask = uint32_t(toInt(w["and"], 0xFFFFFFFF));
        hideWrites_.push_back(hw);
    }
    const Json& r = g["refSkeleton"];
    refSkelField_ = toInt(r["field"]);
    boneStride_ = int(toInt(r["stride"], 0));
    boneNameOff_ = int(toInt(r["name"], 0));
    boneRotOff_ = int(toInt(r["rotation"], 0));
    bonePosOff_ = int(toInt(r["position"], 0));
    boneParentOff_ = int(toInt(r["parent"], 0));
    conjugateRef_ = r["conjugateNonRoot"].b(false);
    namesV_ = parseValue(g["names"]["array"]);
    nameEntryStringOff_ = int(toInt(g["names"]["entryStringOffset"], 0x10));
    nameEncoding_ = g["names"]["encoding"].str("auto");
    const Json& rl = g["roundsLost"];
    for (int s = 0; s < 2; ++s) roundsLost_[s] = parseValue(rl[size_t(s)]);
    const Json& sp = g["speaking"];
    for (int s = 0; s < 2; ++s) speaking_[s] = parseValue(sp[size_t(s)]);
    inMatchV_ = parseValue(g["inMatch"]);
    const Json& cam = g["camera"];
    camera_v_ = parseValue(cam["object"]);
    camLocField_ = toInt(cam["location"]);
    camRotField_ = toInt(cam["rotation"]);
    camFovField_ = toInt(cam["fov"]);
    camRotType_ = cam["rotationType"].str("rotator_int");

    configured_ = player_[0].present && mesh_.present && spaceBasesField_ != 0 && boneStride_ > 0;
    if (!configured_)
        diag_.push_back("game memory layout is not configured - avatar can only be shown in the preview window "
                        "(see docs/REVERSE_ENGINEERING.md)");
}

uintptr_t GameAdapter::resolveBase(const Value& v, int slot) const {
    if (v.base.rfind("global:", 0) == 0) {
        auto it = globals_.find(v.base.substr(7));
        return it == globals_.end() ? 0 : it->second.addr;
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
    for (int64_t off : v.path) {
        uintptr_t next = 0;
        if (!rd(p + uintptr_t(off), next) || !next) return 0;
        p = next;
    }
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
        base = "#" + std::to_string(index);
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
            }
        }
        nameCache_[index] = base;
    }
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
        return true;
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

bool GameAdapter::readSkeleton(uintptr_t mesh, GameSkeleton& out, std::string& err) const {
    // skeletalMesh_ is relative to the mesh component being read.
    uintptr_t skel = 0;
    {
        uintptr_t p = mesh;
        for (int64_t off : skeletalMesh_.path) {
            uintptr_t n = 0;
            if (!rd(p + uintptr_t(off), n) || !n) { err = "skeletalMesh path unreadable"; return false; }
            p = n;
        }
        if (!rd(p + uintptr_t(skeletalMesh_.field), skel) || !skel) { err = "no SkeletalMesh pointer"; return false; }
    }
    uintptr_t data = 0;
    int32_t count = 0;
    if (!rd(skel + uintptr_t(refSkelField_), data) || !rd(skel + uintptr_t(refSkelField_) + 8, count) || !data || count <= 0 ||
        count > 1024) {
        err = "RefSkeleton array unreadable (count " + std::to_string(count) + ")";
        return false;
    }
    std::vector<uint8_t> raw(size_t(count) * size_t(boneStride_));
    if (!rdBytes(data, raw.data(), raw.size())) { err = "RefSkeleton data unreadable"; return false; }
    out = GameSkeleton();
    std::vector<Xform> local(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const uint8_t* b = raw.data() + size_t(i) * size_t(boneStride_);
        int32_t ni, nn, parent;
        float q[4], t[3];
        std::memcpy(&ni, b + boneNameOff_, 4);
        std::memcpy(&nn, b + boneNameOff_ + 4, 4);
        std::memcpy(q, b + boneRotOff_, 16);
        std::memcpy(t, b + bonePosOff_, 12);
        std::memcpy(&parent, b + boneParentOff_, 4);
        out.names.push_back(fname(ni, nn));
        out.parents.push_back(i == 0 || parent < 0 || parent >= i ? -1 : parent);
        Quat r = Quat{q[0], q[1], q[2], q[3]}.normalized();
        if (conjugateRef_ && i > 0) r = r.conjugate();
        local[size_t(i)] = Xform(r, {t[0], t[1], t[2]});
    }
    out.restGlobal.resize(size_t(count));
    for (int i = 0; i < count; ++i) {
        int p = out.parents[size_t(i)];
        out.restGlobal[size_t(i)] = p >= 0 ? out.restGlobal[size_t(p)] * local[size_t(i)] : local[size_t(i)];
    }
    return true;
}

bool GameAdapter::readPose(uintptr_t mesh, size_t boneCount, std::vector<Xform>& out) const {
    uintptr_t data = 0;
    int32_t count = 0;
    if (!rd(mesh + uintptr_t(spaceBasesField_), data) || !rd(mesh + uintptr_t(spaceBasesField_) + 8, count) || !data) return false;
    if (count <= 0 || size_t(count) < boneCount) return false;
    out.resize(boneCount);
    if (boneFormat_ == "matrix64") {
        std::vector<float> m(boneCount * 16);
        if (!rdBytes(data, m.data(), m.size() * 4)) return false;
        for (size_t i = 0; i < boneCount; ++i) {
            Mat4 M;  // Unreal FMatrix is row-vector: transpose into column convention
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) M.m[c][r] = m[i * 16 + size_t(r) * 4 + size_t(c)];
            out[i] = Xform(quatFromMatrix(M), M.translation());
        }
    } else {  // atom32: FQuat(16) + FVector(12) + scale(4)
        std::vector<float> a(boneCount * 8);
        if (!rdBytes(data, a.data(), a.size() * 4)) return false;
        for (size_t i = 0; i < boneCount; ++i) {
            const float* f = &a[i * 8];
            out[i] = Xform(Quat{f[0], f[1], f[2], f[3]}.normalized(), {f[4], f[5], f[6]});
        }
    }
    return true;
}

void GameAdapter::update() {
    if (!configured_) return;
    std::vector<std::string> d;
    for (auto& kv : globals_) d.push_back("global '" + kv.first + "': " + (kv.second.addr ? hex(kv.second.addr) : kv.second.error));

    double v;
    inMatchKnown_ = readValueNumber(inMatchV_, 0, v);
    inMatch_ = inMatchKnown_ ? v != 0 : true;

    for (int s = 0; s < 2; ++s) {
        PlayerState& ps = players_[s];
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
        uintptr_t skm = 0;
        {
            uintptr_t p = mesh;
            bool ok = true;
            for (int64_t off : skeletalMesh_.path) {
                uintptr_t n = 0;
                if (!rd(p + uintptr_t(off), n) || !n) { ok = false; break; }
                p = n;
            }
            if (ok) rd(p + uintptr_t(skeletalMesh_.field), skm);
        }
        uintptr_t key = skm ^ (mesh << 1);
        if (key != ps.meshKey || ps.skeleton.names.empty()) {
            std::string err;
            GameSkeleton sk;
            if (readSkeleton(mesh, sk, err)) {
                ps.skeleton = sk;
                ps.meshKey = key;
                logf("game: P%d character '%s' skeleton with %zu bones", s + 1, ps.character.c_str(), sk.names.size());
            } else {
                ps.valid = false;
                d.push_back(label + err);
                continue;
            }
        }
        if (!readPose(mesh, ps.skeleton.names.size(), ps.pose)) {
            ps.valid = false;
            d.push_back(label + "bone transforms unreadable");
            continue;
        }
        if (c2wFormat_ == "matrix") {
            float m[16];
            if (rdBytes(mesh + uintptr_t(c2wField_), m, sizeof m))
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 4; ++c) ps.componentToWorld.m[c][r] = m[r * 4 + c];
        } else {  // "transform": FQuat + FVector + scale
            float t[8];
            if (rdBytes(mesh + uintptr_t(c2wField_), t, sizeof t)) {
                float sc = t[7] != 0 ? t[7] : 1.0f;
                ps.componentToWorld = Mat4::trs({t[4], t[5], t[6]}, Quat{t[0], t[1], t[2], t[3]}.normalized(), {sc, sc, sc});
            }
        }
        ps.roundsKnown = readValueNumber(roundsLost_[s], s, v);
        ps.roundsLost = ps.roundsKnown ? int(std::lround(v)) : 0;
        ps.speaking = readValueNumber(speaking_[s], s, v) ? (v != 0 ? 1 : 0) : -1;
        ps.valid = true;
        d.push_back(label + "'" + ps.character + "' " + std::to_string(ps.skeleton.names.size()) + " bones" +
                    (ps.roundsKnown ? ", rounds lost " + std::to_string(ps.roundsLost) : ", rounds unknown") +
                    (ps.speaking < 0 ? "" : ps.speaking ? ", speaking" : ""));
    }

    camera_.valid = false;
    if (camera_v_.present) {
        Value cv = camera_v_;
        cv.type = "ptr";
        uintptr_t cam = resolveAddress(cv, 0);
        float loc[3];
        if (cam && rdBytes(cam + uintptr_t(camLocField_), loc, sizeof loc)) {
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
            if (rd(cam + uintptr_t(camFovField_), fov) && fov > 1 && fov < 170) camera_.fovDeg = fov;
            camera_.valid = true;
        }
    }
    d.push_back(std::string("camera: ") + (camera_.valid ? "ok" : "not found"));
    d.push_back(std::string("match state: ") + (inMatchKnown_ ? (inMatch_ ? "in match" : "not in match") : "unknown"));
    diag_ = d;
}

void GameAdapter::setOriginalHidden(int slot, bool hidden) {
    slot &= 1;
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
