#include "LayoutProbe.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <set>

namespace i2v {

namespace {

bool finite(float v) { return std::isfinite(v); }

int32_t i32At(const uint8_t* p) {
    int32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

float f32At(const uint8_t* p) {
    float v;
    std::memcpy(&v, p, 4);
    return v;
}

bool overlaps(int a, int alen, int b, int blen) { return b >= 0 && a < b + blen && b < a + alen; }

// Reads `size` bytes, retrying with a shorter length if the end is unreadable.
size_t readUpTo(const MemReader& read, uint64_t addr, std::vector<uint8_t>& buf, size_t size) {
    buf.assign(size, 0);
    for (size_t n = size; n >= 64; n /= 2)
        if (read(addr, buf.data(), n)) {
            buf.resize(n);
            return n;
        }
    buf.clear();
    return 0;
}

bool findNameOffset(const uint8_t* recs, int count, int stride, const NameResolver& names, int& nameOff) {
    for (int no = 0; no + 8 <= stride; no += 4) {
        std::set<std::string> uniq;
        bool ok = true;
        for (int i = 0; i < count && ok; ++i) {
            const uint8_t* r = recs + size_t(i) * size_t(stride);
            int32_t idx = i32At(r + no), num = i32At(r + no + 4);
            if (idx <= 0 || num < 0 || num > 4096) { ok = false; break; }
            std::string n = names(idx, num);
            if (n.empty()) ok = false;
            else uniq.insert(n);
        }
        if (ok && uniq.size() * 10 >= size_t(count) * 9) {
            nameOff = no;
            return true;
        }
    }
    return false;
}

bool findParentOffset(const uint8_t* recs, int count, int stride, int nameOff, int& parentOff) {
    for (int po = 0; po + 4 <= stride; po += 4) {
        if (overlaps(po, 4, nameOff, 8)) continue;
        int32_t p0 = i32At(recs + po);
        if (p0 != -1 && p0 != 0) continue;
        bool ok = true, anyNonZero = false;
        for (int i = 1; i < count && ok; ++i) {
            int32_t p = i32At(recs + size_t(i) * size_t(stride) + size_t(po));
            if (p < 0 || p >= i) ok = false;
            if (p > 0) anyNonZero = true;
        }
        if (ok && (anyNonZero || count <= 2)) {
            parentOff = po;
            return true;
        }
    }
    return false;
}

bool quatsAt(const uint8_t* recs, int count, int stride, int off) {
    for (int i = 0; i < count; ++i) {
        const uint8_t* r = recs + size_t(i) * size_t(stride) + size_t(off);
        float x = f32At(r), y = f32At(r + 4), z = f32At(r + 8), w = f32At(r + 12);
        if (!finite(x) || !finite(y) || !finite(z) || !finite(w)) return false;
        float l = x * x + y * y + z * z + w * w;
        if (l < 0.97f || l > 1.03f) return false;
    }
    return true;
}

bool positionsAt(const uint8_t* recs, int count, int stride, int off) {
    bool anyNonZero = false;
    for (int i = 0; i < count; ++i) {
        const uint8_t* r = recs + size_t(i) * size_t(stride) + size_t(off);
        for (int k = 0; k < 3; ++k) {
            float v = f32At(r + 4 * k);
            if (!finite(v) || std::fabs(v) > 1000.0f) return false;
            if (std::fabs(v) > 1e-4f) anyNonZero = true;
        }
    }
    return anyNonZero;
}

}  // namespace

int64_t readDisplacement(const uint8_t* bytes, int size) {
    if (size == 1) return int8_t(bytes[0]);
    if (size == 2) {
        int16_t v;
        std::memcpy(&v, bytes, 2);
        return v;
    }
    int32_t v;
    std::memcpy(&v, bytes, 4);
    return v;
}

bool probeRefSkeleton(const MemReader& read, const std::vector<uint64_t>& objects, int scanBytes, int boneCount,
                      const NameResolver& names, RefSkeletonLayout& out, std::string& log) {
    std::vector<uint8_t> obj, recs;
    for (uint64_t o : objects) {
        if (o < 0x10000) continue;
        size_t n = readUpTo(read, o, obj, size_t(scanBytes));
        if (n < 16) continue;
        for (size_t f = 0; f + 16 <= n; f += 8) {
            uint64_t data;
            std::memcpy(&data, &obj[f], 8);
            int32_t count = i32At(&obj[f + 8]), max = i32At(&obj[f + 12]);
            if (data < 0x10000 || (data & 3) != 0) continue;
            if (count < 2 || count > 1024 || max < count || max > count * 4 + 256) continue;
            if (boneCount > 0 && count != boneCount) continue;
            for (int stride = 16; stride <= 256; stride += 4) {
                recs.assign(size_t(count) * size_t(stride), 0);
                if (!read(data, recs.data(), recs.size())) break;  // longer strides will not be readable either
                int nameOff = 0, parentOff = -1;
                if (!findNameOffset(recs.data(), count, stride, names, nameOff)) continue;
                if (!findParentOffset(recs.data(), count, stride, nameOff, parentOff)) continue;
                int rotOff = -1, posOff = -1;
                for (int ro = 0; ro + 16 <= stride && posOff < 0; ro += 4) {
                    if (overlaps(ro, 16, nameOff, 8) || overlaps(ro, 16, parentOff, 4)) continue;
                    if (!quatsAt(recs.data(), count, stride, ro)) continue;
                    // UE3 VJointPos: Orientation followed by Position. Fall back to the position just before.
                    for (int po : {ro + 16, ro - 12}) {
                        if (po < 0 || po + 12 > stride) continue;
                        if (overlaps(po, 12, nameOff, 8) || overlaps(po, 12, parentOff, 4)) continue;
                        if (positionsAt(recs.data(), count, stride, po)) {
                            rotOff = ro;
                            posOff = po;
                            break;
                        }
                    }
                }
                if (posOff < 0) continue;
                out = RefSkeletonLayout();
                out.ok = true;
                out.object = o;
                out.arrayField = int64_t(f);
                out.stride = stride;
                out.name = nameOff;
                out.parent = parentOff;
                out.rotation = rotOff;
                out.position = posOff;
                char b[200];
                std::snprintf(b, sizeof b, "ref skeleton found: array +0x%llX, %d bones, stride %d, name +%d, rotation +%d, position +%d, parent +%d",
                              (unsigned long long)f, count, stride, nameOff, rotOff, posOff, parentOff);
                log = b;
                return true;
            }
        }
    }
    log = "ref skeleton not found";
    return false;
}

void buildRestGlobals(const std::vector<int>& parents, const std::vector<Xform>& local, bool conjugateNonRoot,
                      std::vector<Xform>& globals) {
    globals.resize(local.size());
    for (size_t i = 0; i < local.size(); ++i) {
        Xform l = local[i];
        if (conjugateNonRoot && i > 0) l.r = l.r.conjugate();
        int p = parents[i];
        globals[i] = p >= 0 && size_t(p) < i ? globals[size_t(p)] * l : l;
    }
}

bool readRefSkeleton(const MemReader& read, const RefSkeletonLayout& L, const NameResolver& names, GameSkeleton& out,
                     std::vector<Xform>& restLocal, std::string& err) {
    uint8_t hdr[16];
    if (!read(L.object + uint64_t(L.arrayField), hdr, sizeof hdr)) { err = "RefSkeleton array unreadable"; return false; }
    uint64_t data;
    std::memcpy(&data, hdr, 8);
    int32_t count = i32At(hdr + 8);
    if (!data || count <= 0 || count > 1024 || L.stride <= 0) {
        err = "RefSkeleton array invalid (count " + std::to_string(count) + ")";
        return false;
    }
    std::vector<uint8_t> raw(size_t(count) * size_t(L.stride));
    if (!read(data, raw.data(), raw.size())) { err = "RefSkeleton data unreadable"; return false; }
    out = GameSkeleton();
    restLocal.assign(size_t(count), Xform());
    for (int i = 0; i < count; ++i) {
        const uint8_t* b = raw.data() + size_t(i) * size_t(L.stride);
        out.names.push_back(names(i32At(b + L.name), i32At(b + L.name + 4)));
        int32_t parent = L.parent >= 0 ? i32At(b + L.parent) : -1;
        out.parents.push_back(i == 0 || parent < 0 || parent >= i ? -1 : parent);
        Quat q;
        if (L.rotation >= 0) q = Quat{f32At(b + L.rotation), f32At(b + L.rotation + 4), f32At(b + L.rotation + 8), f32At(b + L.rotation + 12)}.normalized();
        Vec3 t;
        if (L.position >= 0) t = {f32At(b + L.position), f32At(b + L.position + 4), f32At(b + L.position + 8)};
        restLocal[size_t(i)] = Xform(q, t);
    }
    buildRestGlobals(out.parents, restLocal, L.conjugateNonRoot, out.restGlobal);
    return true;
}

bool detectConjugateNonRoot(const std::vector<int>& parents, const std::vector<Xform>& local,
                            const std::vector<std::string>& names, const Vec3& up) {
    // The correct convention puts the head well above the feet.
    std::vector<size_t> heads, feet;
    for (size_t i = 0; i < names.size() && i < local.size(); ++i) {
        std::string n = names[i];
        for (auto& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (n.find("head") != std::string::npos && n.find("track") == std::string::npos) heads.push_back(i);
        else if (n.find("foot") != std::string::npos || n.find("ankle") != std::string::npos) feet.push_back(i);
    }
    if (heads.empty() || feet.empty()) return false;
    auto score = [&](bool conj) {
        std::vector<Xform> g;
        buildRestGlobals(parents, local, conj, g);
        double h = 0, f = 0;
        for (size_t i : heads) h += dot(g[i].t, up);
        for (size_t i : feet) f += dot(g[i].t, up);
        return h / double(heads.size()) - f / double(feet.size());
    };
    double raw = score(false), conj = score(true);
    return conj > raw && conj > 0 && (raw <= 0 || conj > raw * 1.1);
}

namespace {
bool rowMatrixToXform(const float* m, Xform& out, bool invert) {
    for (int k = 0; k < 16; ++k) if (!finite(m[k])) return false;
    if (std::fabs(m[3]) > 1e-3f || std::fabs(m[7]) > 1e-3f || std::fabs(m[11]) > 1e-3f || std::fabs(m[15] - 1) > 1e-3f) return false;
    Vec3 r0{m[0], m[1], m[2]}, r1{m[4], m[5], m[6]}, r2{m[8], m[9], m[10]};
    if (std::fabs(length(r0) - 1) > 0.02f || std::fabs(length(r1) - 1) > 0.02f || std::fabs(length(r2) - 1) > 0.02f) return false;
    if (std::fabs(dot(r0, r1)) > 0.02f || std::fabs(dot(r0, r2)) > 0.02f || std::fabs(dot(r1, r2)) > 0.02f) return false;
    Mat4 M;  // row-vector storage -> column convention
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) M.m[c][r] = m[r * 4 + c];
    if (invert) M = M.inverse();
    out = Xform(quatFromMatrix(M), M.translation());
    return true;
}
}  // namespace

bool probeBindPose(const MemReader& read, const std::vector<uint64_t>& objects, int scanBytes, int boneCount,
                   std::vector<Xform>& bindGlobal, std::string& log) {
    std::vector<uint8_t> obj;
    std::vector<float> mats;
    if (boneCount < 2 || boneCount > 1024) return false;
    for (uint64_t o : objects) {
        if (o < 0x10000) continue;
        size_t n = readUpTo(read, o, obj, size_t(scanBytes));
        for (size_t f = 0; f + 16 <= n; f += 8) {
            uint64_t data;
            std::memcpy(&data, &obj[f], 8);
            int32_t count = i32At(&obj[f + 8]), max = i32At(&obj[f + 12]);
            if (data < 0x10000 || (data & 3) != 0 || count != boneCount || max < count || max > count * 4 + 256) continue;
            mats.assign(size_t(count) * 16, 0.0f);
            if (!read(data, mats.data(), mats.size() * 4)) continue;
            std::vector<Xform> g(static_cast<size_t>(count));
            bool ok = true, anyMoved = false;
            for (int i = 0; i < count && ok; ++i) {
                ok = rowMatrixToXform(&mats[size_t(i) * 16], g[size_t(i)], true);
                if (ok && length(g[size_t(i)].t) > 1.0f) anyMoved = true;
            }
            if (!ok || !anyMoved) continue;
            bindGlobal = g;
            char b[96];
            std::snprintf(b, sizeof b, "bind pose found: array +0x%llX", (unsigned long long)f);
            log = b;
            return true;
        }
    }
    log = "bind pose not found";
    return false;
}

bool conjugateFromBindPose(const std::vector<int>& parents, const std::vector<Xform>& local,
                           const std::vector<Xform>& bindGlobal, bool& conjugateNonRoot) {
    auto err = [&](bool conj) {
        std::vector<Xform> g;
        buildRestGlobals(parents, local, conj, g);
        double e = 0;
        for (size_t i = 0; i < g.size() && i < bindGlobal.size(); ++i) e += length(g[i].t - bindGlobal[i].t);
        return e / double(std::max<size_t>(1, g.size()));
    };
    double raw = err(false), conj = err(true);
    if (std::min(raw, conj) > 2.0) return false;  // neither reproduces the bind pose (cm)
    if (std::fabs(raw - conj) < 1e-3) return false;
    conjugateNonRoot = conj < raw;
    return true;
}

bool probeLocalToWorld(const MemReader& read, uint64_t object, int scanBytes, int64_t& field) {
    std::vector<uint8_t> buf;
    size_t n = readUpTo(read, object, buf, size_t(scanBytes));
    for (size_t off = 0; off + 64 <= n; off += 4) {
        float m[16];
        std::memcpy(m, &buf[off], 64);
        bool ok = true;
        for (float v : m) ok &= finite(v);
        if (!ok) continue;
        if (std::fabs(m[3]) > 1e-4f || std::fabs(m[7]) > 1e-4f || std::fabs(m[11]) > 1e-4f || std::fabs(m[15] - 1) > 1e-4f) continue;
        Vec3 r0{m[0], m[1], m[2]}, r1{m[4], m[5], m[6]}, r2{m[8], m[9], m[10]}, t{m[12], m[13], m[14]};
        float l0 = length(r0), l1 = length(r1), l2 = length(r2);
        if (l0 < 1e-3f || l0 > 1000.0f) continue;
        if (std::fabs(l1 - l0) > 0.02f * l0 || std::fabs(l2 - l0) > 0.02f * l0) continue;
        float l2sq = l0 * l0;
        if (std::fabs(dot(r0, r1)) > 0.02f * l2sq || std::fabs(dot(r0, r2)) > 0.02f * l2sq || std::fabs(dot(r1, r2)) > 0.02f * l2sq) continue;
        if (length(t) > 1e6f) continue;
        bool identityRot = std::fabs(m[0] - 1) < 1e-5f && std::fabs(m[5] - 1) < 1e-5f && std::fabs(m[10] - 1) < 1e-5f;
        if (identityRot && length(t) < 1e-3f) continue;
        field = int64_t(off);
        return true;
    }
    return false;
}

bool atomsLookLocal(const std::vector<Xform>& atoms, const std::vector<Xform>& restLocal, const GameSkeleton& skeleton) {
    double eLocal = 0, eComp = 0;
    size_t n = std::min({atoms.size(), restLocal.size(), skeleton.restGlobal.size()});
    for (size_t i = 1; i < n; ++i) {
        eLocal += length(atoms[i].t - restLocal[i].t);
        eComp += length(atoms[i].t - skeleton.restGlobal[i].t);
    }
    return eLocal <= eComp;
}

bool atomsConjugatedVsRef(const std::vector<Xform>& atoms, const std::vector<Xform>& restLocal) {
    double same = 0, conj = 0;
    size_t n = std::min(atoms.size(), restLocal.size());
    for (size_t i = 1; i < n; ++i) {
        same += std::fabs(dot(atoms[i].r, restLocal[i].r));
        conj += std::fabs(dot(atoms[i].r, restLocal[i].r.conjugate()));
    }
    return conj > same + 0.05 * double(n);
}

void localToComponent(const std::vector<int>& parents, bool conjugateNonRoot, std::vector<Xform>& pose) {
    for (size_t i = 0; i < pose.size(); ++i) {
        Xform l = pose[i];
        if (conjugateNonRoot && i > 0) l.r = l.r.conjugate();
        int p = i < parents.size() ? parents[i] : -1;
        pose[i] = p >= 0 && size_t(p) < i ? pose[size_t(p)] * l : l;
    }
}

float poseScaleRatio(const std::vector<Xform>& pose, const GameSkeleton& sk) {
    double a = 0, b = 0;
    size_t n = std::min(pose.size(), sk.restGlobal.size());
    for (size_t i = 0; i < n; ++i) {
        int p = sk.parents[i];
        if (p < 0) continue;
        float lr = length(sk.restGlobal[i].t - sk.restGlobal[size_t(p)].t);
        if (lr < 1.0f) continue;
        a += length(pose[i].t - pose[size_t(p)].t);
        b += lr;
    }
    return b > 0 ? float(a / b) : 1.0f;
}

void scalePose(std::vector<Xform>& pose, float s) {
    if (pose.empty()) return;
    Vec3 root = pose[0].t;
    for (auto& x : pose) x.t = root + (x.t - root) * s;
}

}  // namespace i2v
