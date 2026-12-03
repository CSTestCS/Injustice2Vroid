#include "Avatar.h"

#include <cstring>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <algorithm>

#include "Json.h"

namespace i2v {

namespace {

const char* kHumanNames[kHumanBoneCount] = {
    "hips", "spine", "chest", "upperChest", "neck", "head", "leftEye", "rightEye", "jaw",
    "leftUpperLeg", "leftLowerLeg", "leftFoot", "leftToes",
    "rightUpperLeg", "rightLowerLeg", "rightFoot", "rightToes",
    "leftShoulder", "leftUpperArm", "leftLowerArm", "leftHand",
    "rightShoulder", "rightUpperArm", "rightLowerArm", "rightHand",
    "leftThumbMetacarpal", "leftThumbProximal", "leftThumbDistal",
    "leftIndexProximal", "leftIndexIntermediate", "leftIndexDistal",
    "leftMiddleProximal", "leftMiddleIntermediate", "leftMiddleDistal",
    "leftRingProximal", "leftRingIntermediate", "leftRingDistal",
    "leftLittleProximal", "leftLittleIntermediate", "leftLittleDistal",
    "rightThumbMetacarpal", "rightThumbProximal", "rightThumbDistal",
    "rightIndexProximal", "rightIndexIntermediate", "rightIndexDistal",
    "rightMiddleProximal", "rightMiddleIntermediate", "rightMiddleDistal",
    "rightRingProximal", "rightRingIntermediate", "rightRingDistal",
    "rightLittleProximal", "rightLittleIntermediate", "rightLittleDistal",
};

float srgbToLinear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// ---------------------------------------------------------------- glTF access
struct Glb {
    Json json;
    const uint8_t* bin = nullptr;
    size_t binSize = 0;
};

uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

bool parseGlb(const std::vector<uint8_t>& data, Glb& g, std::string& err) {
    if (data.size() < 20 || std::memcmp(data.data(), "glTF", 4) != 0) { err = "not a glTF binary (.vrm) file"; return false; }
    uint32_t version = rd32(&data[4]);
    if (version != 2) { err = "unsupported glTF version " + std::to_string(version); return false; }
    size_t total = std::min<size_t>(rd32(&data[8]), data.size());
    size_t off = 12;
    bool haveJson = false;
    while (off + 8 <= total) {
        uint32_t len = rd32(&data[off]);
        uint32_t type = rd32(&data[off + 4]);
        off += 8;
        if (off + len > total) { err = "truncated GLB chunk"; return false; }
        if (type == 0x4E4F534A) {  // JSON
            try {
                g.json = Json::parse(std::string(reinterpret_cast<const char*>(&data[off]), len));
            } catch (const std::exception& e) {
                err = e.what();
                return false;
            }
            haveJson = true;
        } else if (type == 0x004E4942) {  // BIN
            g.bin = &data[off];
            g.binSize = len;
        }
        off += (len + 3) & ~3u;
    }
    if (!haveJson) { err = "GLB has no JSON chunk"; return false; }
    return true;
}

int componentCount(const std::string& type) {
    if (type == "SCALAR") return 1;
    if (type == "VEC2") return 2;
    if (type == "VEC3") return 3;
    if (type == "VEC4") return 4;
    if (type == "MAT4") return 16;
    if (type == "MAT3") return 9;
    if (type == "MAT2") return 4;
    return 0;
}

int componentSize(int ct) {
    switch (ct) {
        case 5120: case 5121: return 1;
        case 5122: case 5123: return 2;
        case 5125: case 5126: return 4;
    }
    return 0;
}

float readComponent(const uint8_t* p, int ct, bool normalized) {
    switch (ct) {
        case 5120: { int8_t v; std::memcpy(&v, p, 1); return normalized ? std::max(v / 127.0f, -1.0f) : float(v); }
        case 5121: { uint8_t v = *p; return normalized ? v / 255.0f : float(v); }
        case 5122: { int16_t v; std::memcpy(&v, p, 2); return normalized ? std::max(v / 32767.0f, -1.0f) : float(v); }
        case 5123: { uint16_t v; std::memcpy(&v, p, 2); return normalized ? v / 65535.0f : float(v); }
        case 5125: { uint32_t v; std::memcpy(&v, p, 4); return float(v); }
        case 5126: { float v; std::memcpy(&v, p, 4); return v; }
    }
    return 0;
}

uint32_t readIndex(const uint8_t* p, int ct) {
    switch (ct) {
        case 5121: return *p;
        case 5123: { uint16_t v; std::memcpy(&v, p, 2); return v; }
        case 5125: { uint32_t v; std::memcpy(&v, p, 4); return v; }
    }
    return 0;
}

const uint8_t* viewData(const Glb& g, int viewIdx, size_t extraOffset, size_t needed, size_t* strideOut) {
    const Json& bv = g.json["bufferViews"][size_t(viewIdx)];
    if (!bv.isObject()) throw std::runtime_error("bad bufferView index");
    if (bv["buffer"].i() != 0) throw std::runtime_error("external buffers are not supported in .vrm files");
    size_t off = size_t(bv["byteOffset"].num(0)) + extraOffset;
    size_t len = size_t(bv["byteLength"].num(0));
    if (off > g.binSize || off + needed > g.binSize || extraOffset > len)
        throw std::runtime_error("accessor reads past end of buffer");
    if (strideOut) *strideOut = size_t(bv["byteStride"].num(0));
    return g.bin + off;
}

// Reads an accessor into floats (count * comps). Handles strides, normalisation and sparse data.
std::vector<float> readFloats(const Glb& g, int accIdx, int& comps, size_t& count) {
    const Json& acc = g.json["accessors"][size_t(accIdx)];
    if (!acc.isObject()) throw std::runtime_error("bad accessor index");
    comps = componentCount(acc["type"].str());
    count = size_t(acc["count"].num(0));
    int ct = acc["componentType"].i();
    int cs = componentSize(ct);
    if (!comps || !cs) throw std::runtime_error("unsupported accessor format");
    bool norm = acc["normalized"].b(false);
    std::vector<float> out(count * size_t(comps), 0.0f);
    if (acc.has("bufferView")) {
        size_t elem = size_t(cs * comps);
        size_t stride = 0;
        size_t need = count ? elem : 0;
        const uint8_t* base = viewData(g, acc["bufferView"].i(), size_t(acc["byteOffset"].num(0)), need, &stride);
        if (!stride) stride = elem;
        const uint8_t* end = g.bin + g.binSize;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* e = base + i * stride;
            if (e + elem > end) throw std::runtime_error("accessor out of range");
            for (int c = 0; c < comps; ++c) out[i * comps + c] = readComponent(e + c * cs, ct, norm);
        }
    }
    const Json& sp = acc["sparse"];
    if (sp.isObject()) {
        size_t n = size_t(sp["count"].num(0));
        const Json& si = sp["indices"];
        const Json& sv = sp["values"];
        int ict = si["componentType"].i();
        const uint8_t* ib = viewData(g, si["bufferView"].i(), size_t(si["byteOffset"].num(0)), n * componentSize(ict), nullptr);
        const uint8_t* vb = viewData(g, sv["bufferView"].i(), size_t(sv["byteOffset"].num(0)), n * cs * comps, nullptr);
        for (size_t k = 0; k < n; ++k) {
            uint32_t idx = readIndex(ib + k * componentSize(ict), ict);
            if (idx >= count) continue;
            for (int c = 0; c < comps; ++c) out[idx * comps + c] = readComponent(vb + (k * comps + c) * cs, ct, norm);
        }
    }
    return out;
}

Xform nodeLocal(const Json& n, Mat4& matOut) {
    if (n["matrix"].isArray() && n["matrix"].size() == 16) {
        float a[16];
        for (int k = 0; k < 16; ++k) a[k] = n["matrix"][size_t(k)].f();
        matOut = Mat4::fromArrayColumnMajor(a);
        return {quatFromMatrix(matOut), matOut.translation()};
    }
    Vec3 t, s{1, 1, 1};
    Quat r;
    float tmp[4] = {0, 0, 0, 1};
    if (jsonFloats(n["translation"], tmp, 3)) t = {tmp[0], tmp[1], tmp[2]};
    float rq[4] = {0, 0, 0, 1};
    if (jsonFloats(n["rotation"], rq, 4)) r = Quat{rq[0], rq[1], rq[2], rq[3]}.normalized();
    float sc[3] = {1, 1, 1};
    if (jsonFloats(n["scale"], sc, 3)) s = {sc[0], sc[1], sc[2]};
    matOut = Mat4::trs(t, r, s);
    return {r, t};
}

std::string vrm0ExpressionName(std::string p) {
    for (auto& c : p) c = char(std::tolower((unsigned char)c));
    static const std::map<std::string, std::string> m = {
        {"a", "aa"}, {"i", "ih"}, {"u", "ou"}, {"e", "ee"}, {"o", "oh"},
        {"blink", "blink"}, {"blink_l", "blinkLeft"}, {"blink_r", "blinkRight"},
        {"joy", "happy"}, {"angry", "angry"}, {"sorrow", "sad"}, {"fun", "relaxed"},
        {"neutral", "neutral"}, {"lookup", "lookUp"}, {"lookdown", "lookDown"},
        {"lookleft", "lookLeft"}, {"lookright", "lookRight"}};
    auto it = m.find(p);
    return it == m.end() ? std::string() : it->second;
}

void readMaterials(const Glb& g, Avatar& av) {
    const Json& mats = g.json["materials"];
    const Json& textures = g.json["textures"];
    auto texImage = [&](const Json& texInfo) -> int {
        if (!texInfo.isObject() || !texInfo.has("index")) return -1;
        const Json& t = textures[size_t(texInfo["index"].i())];
        return t.has("source") ? t["source"].i() : -1;
    };
    // VRM 0.x stores MToon parameters separately, keyed by material name.
    std::map<std::string, const Json*> vrm0Props;
    const Json& mp = g.json["extensions"]["VRM"]["materialProperties"];
    for (auto& p : mp.items()) vrm0Props[p["name"].str()] = &p;

    for (size_t mi = 0; mi < mats.size(); ++mi) {
        const Json& m = mats[mi];
        Material mat;
        mat.name = m["name"].str("material" + std::to_string(mi));
        const Json& pbr = m["pbrMetallicRoughness"];
        jsonFloats(pbr["baseColorFactor"], mat.baseColor, 4);
        mat.baseTex = texImage(pbr["baseColorTexture"]);
        jsonFloats(m["emissiveFactor"], mat.emissive, 3);
        mat.emissiveTex = texImage(m["emissiveTexture"]);
        std::string am = m["alphaMode"].str("OPAQUE");
        mat.alphaMode = am == "MASK" ? AlphaMode::Mask : am == "BLEND" ? AlphaMode::Blend : AlphaMode::Opaque;
        mat.alphaCutoff = m["alphaCutoff"].f(0.5f);
        mat.doubleSided = m["doubleSided"].b(false);
        mat.unlit = m["extensions"].has("KHR_materials_unlit");
        for (int k = 0; k < 3; ++k) mat.shadeColor[k] = mat.baseColor[k] * 0.8f;

        const Json& mt = m["extensions"]["VRMC_materials_mtoon"];
        if (mt.isObject()) {
            mat.unlit = false;
            jsonFloats(mt["shadeColorFactor"], mat.shadeColor, 3);
            mat.shadeTex = texImage(mt["shadeMultiplyTexture"]);
            mat.shadeShift = mt["shadingShiftFactor"].f(0.0f);
            mat.shadeToony = mt["shadingToonyFactor"].f(0.9f);
            jsonFloats(mt["parametricRimColorFactor"], mat.rimColor, 3);
            mat.rimPower = mt["parametricRimFresnelPowerFactor"].f(5.0f);
            if (mt["outlineWidthMode"].str("none") != "none") mat.outlineWidth = mt["outlineWidthFactor"].f(0.0f);
            jsonFloats(mt["outlineColorFactor"], mat.outlineColor, 3);
            mat.renderQueue = mt["renderQueueOffsetNumber"].i(0);
        }
        auto it = vrm0Props.find(mat.name);
        if (it != vrm0Props.end() && (*it->second)["shader"].str() == "VRM/MToon") {
            const Json& p = *it->second;
            const Json& fp = p["floatProperties"];
            const Json& vp = p["vectorProperties"];
            const Json& tp = p["textureProperties"];
            auto color = [&](const char* key, float* out, int n) {
                float tmp[4] = {out[0], out[1], out[2], n > 3 ? out[3] : 1.0f};
                if (jsonFloats(vp[key], tmp, size_t(n))) {
                    for (int k = 0; k < std::min(n, 3); ++k) out[k] = srgbToLinear(tmp[k]);
                    if (n > 3) out[3] = tmp[3];
                }
            };
            color("_Color", mat.baseColor, 4);
            color("_ShadeColor", mat.shadeColor, 3);
            color("_EmissionColor", mat.emissive, 3);
            color("_RimColor", mat.rimColor, 3);
            color("_OutlineColor", mat.outlineColor, 3);
            mat.rimPower = fp["_RimFresnelPower"].f(mat.rimPower);
            mat.shadeShift = fp["_ShadeShift"].f(0.0f);
            mat.shadeToony = fp["_ShadeToony"].f(0.9f);
            mat.alphaCutoff = fp["_Cutoff"].f(0.5f);
            if (fp["_OutlineWidthMode"].i(0) != 0) mat.outlineWidth = fp["_OutlineWidth"].f(0.0f) * 0.01f;
            int blend = fp["_BlendMode"].i(0);
            mat.alphaMode = blend == 1 ? AlphaMode::Mask : blend >= 2 ? AlphaMode::Blend : AlphaMode::Opaque;
            mat.doubleSided = fp["_CullMode"].i(2) == 0;
            auto tex = [&](const char* key) -> int {
                if (!tp.has(key)) return -1;
                const Json& t = textures[size_t(tp[key].i())];
                return t.has("source") ? t["source"].i() : -1;
            };
            if (tp.has("_MainTex")) mat.baseTex = tex("_MainTex");
            if (tp.has("_ShadeTexture")) mat.shadeTex = tex("_ShadeTexture");
            if (tp.has("_EmissionMap")) mat.emissiveTex = tex("_EmissionMap");
            mat.renderQueue = p["renderQueue"].i(2000) - 2000;
            mat.unlit = false;
        }
        av.materials.push_back(mat);
    }
    if (av.materials.empty()) av.materials.push_back(Material{"default"});
}

void readImages(const Glb& g, Avatar& av) {
    const Json& imgs = g.json["images"];
    for (size_t i = 0; i < imgs.size(); ++i) {
        const Json& im = imgs[i];
        Image out;
        out.name = im["name"].str("image" + std::to_string(i));
        out.mime = im["mimeType"].str("image/png");
        if (im.has("bufferView")) {
            const Json& bv = g.json["bufferViews"][size_t(im["bufferView"].i())];
            size_t off = size_t(bv["byteOffset"].num(0)), len = size_t(bv["byteLength"].num(0));
            if (off + len <= g.binSize) out.bytes.assign(g.bin + off, g.bin + off + len);
        }
        av.images.push_back(std::move(out));
    }
}

}  // namespace

const char* humanBoneName(HB b) { return int(b) >= 0 && int(b) < kHumanBoneCount ? kHumanNames[int(b)] : ""; }

int humanBoneFromName(const std::string& name) {
    // VRM 0.x thumb naming shifted by one joint in VRM 1.0.
    static const std::map<std::string, std::string> vrm0 = {
        {"leftThumbProximal@0", "leftThumbMetacarpal"}, {"leftThumbIntermediate", "leftThumbProximal"},
        {"rightThumbProximal@0", "rightThumbMetacarpal"}, {"rightThumbIntermediate", "rightThumbProximal"}};
    auto it = vrm0.find(name);
    const std::string& n = it == vrm0.end() ? name : it->second;
    for (int k = 0; k < kHumanBoneCount; ++k)
        if (n == kHumanNames[k]) return k;
    return -1;
}

HB humanBoneParent(HB b) {
    switch (b) {
        case HB::Hips: return HB::Hips;
        case HB::Spine: return HB::Hips;
        case HB::Chest: return HB::Spine;
        case HB::UpperChest: return HB::Chest;
        case HB::Neck: return HB::UpperChest;
        case HB::Head: return HB::Neck;
        case HB::LeftEye: case HB::RightEye: case HB::Jaw: return HB::Head;
        case HB::LeftUpperLeg: case HB::RightUpperLeg: return HB::Hips;
        case HB::LeftLowerLeg: return HB::LeftUpperLeg;
        case HB::RightLowerLeg: return HB::RightUpperLeg;
        case HB::LeftFoot: return HB::LeftLowerLeg;
        case HB::RightFoot: return HB::RightLowerLeg;
        case HB::LeftToes: return HB::LeftFoot;
        case HB::RightToes: return HB::RightFoot;
        case HB::LeftShoulder: case HB::RightShoulder: return HB::UpperChest;
        case HB::LeftUpperArm: return HB::LeftShoulder;
        case HB::RightUpperArm: return HB::RightShoulder;
        case HB::LeftLowerArm: return HB::LeftUpperArm;
        case HB::RightLowerArm: return HB::RightUpperArm;
        case HB::LeftHand: return HB::LeftLowerArm;
        case HB::RightHand: return HB::RightLowerArm;
        default: break;
    }
    int k = int(b);
    int base = k >= int(HB::RightThumbMetacarpal) ? int(HB::RightThumbMetacarpal) : int(HB::LeftThumbMetacarpal);
    HB hand = k >= int(HB::RightThumbMetacarpal) ? HB::RightHand : HB::LeftHand;
    int within = (k - base) % 3;
    return within == 0 ? hand : HB(k - 1);
}

void Avatar::recomputeRestGlobals() {
    for (int b : boneOrder) {
        Bone& bone = bones[size_t(b)];
        bone.restGlobal = bone.parent >= 0 ? bones[size_t(bone.parent)].restGlobal * bone.restLocal : bone.restLocal;
    }
    if (!vertices.empty()) {
        boundsMin = boundsMax = vertices[0].pos;
        for (auto& v : vertices) {
            boundsMin = {std::min(boundsMin.x, v.pos.x), std::min(boundsMin.y, v.pos.y), std::min(boundsMin.z, v.pos.z)};
            boundsMax = {std::max(boundsMax.x, v.pos.x), std::max(boundsMax.y, v.pos.y), std::max(boundsMax.z, v.pos.z)};
        }
    }
}

void Avatar::transformBasis(const float B[9], float s) {
    auto mv = [&](const Vec3& v) {
        return Vec3{B[0] * v.x + B[1] * v.y + B[2] * v.z, B[3] * v.x + B[4] * v.y + B[5] * v.z, B[6] * v.x + B[7] * v.y + B[8] * v.z};
    };
    float det = B[0] * (B[4] * B[8] - B[5] * B[7]) - B[1] * (B[3] * B[8] - B[5] * B[6]) + B[2] * (B[3] * B[7] - B[4] * B[6]);
    // Rotation R -> B R B^T. Build via matrix to support reflections.
    auto mq = [&](const Quat& q) {
        Mat4 R = Mat4::trs({}, q, {1, 1, 1});
        Mat4 Bm, Bt;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) { Bm.m[r][c] = B[r * 3 + c]; Bt.m[c][r] = B[r * 3 + c]; }
        return quatFromMatrix(Bm * R * Bt);
    };
    for (auto& b : bones) {
        b.restLocal.r = mq(b.restLocal.r);
        b.restLocal.t = mv(b.restLocal.t) * s;
    }
    for (auto& v : vertices) { v.pos = mv(v.pos) * s; v.normal = normalize(mv(v.normal)); }
    for (auto& m : morphs)
        for (auto& d : m.deltas) { d.dpos = mv(d.dpos) * s; d.dnormal = mv(d.dnormal); }
    for (auto& c : colliders) { c.offset = mv(c.offset) * s; c.tail = mv(c.tail) * s; c.radius *= s; }
    for (auto& ch : springs)
        for (auto& j : ch.joints) { j.tailLocal = mv(j.tailLocal) * s; j.hitRadius *= s; j.gravityDir = normalize(mv(j.gravityDir)); j.gravityPower *= s; j.stiffness *= s; }
    for (auto& m : materials) m.outlineWidth *= s;
    for (auto& c : constraints) c.axis = normalize(mv(c.axis));
    if (det < 0)
        for (size_t i = 0; i + 2 < indices.size(); i += 3) std::swap(indices[i + 1], indices[i + 2]);
    recomputeRestGlobals();
}

void Avatar::transformRigid(const Xform& x) {
    // Root bones absorb the transform; vertices are in model space so move them too.
    for (auto& b : bones)
        if (b.parent < 0) b.restLocal = x * b.restLocal;
    for (auto& v : vertices) { v.pos = x.apply(v.pos); v.normal = x.r.rotate(v.normal); }
    for (auto& m : morphs)
        for (auto& d : m.deltas) { d.dpos = x.r.rotate(d.dpos); d.dnormal = x.r.rotate(d.dnormal); }
    // Gravity directions are expressed in world space and stay world-down.
    recomputeRestGlobals();
}

void Avatar::scaleUniform(float s) {
    const float I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    transformBasis(I, s);
}

std::vector<std::string> Avatar::materialNames() const {
    std::vector<std::string> out;
    for (auto& m : materials) out.push_back(m.name);
    return out;
}

void applyNodeConstraints(const Avatar& av, std::vector<Xform>& G) {
    if (av.constraints.empty() || G.size() != av.bones.size()) return;
    std::vector<std::vector<int>> children(av.bones.size());
    for (size_t b = 0; b < av.bones.size(); ++b)
        if (av.bones[b].parent >= 0) children[size_t(av.bones[b].parent)].push_back(int(b));
    auto localRot = [&](int b) {
        int p = av.bones[size_t(b)].parent;
        return p >= 0 ? (G[size_t(p)].r.conjugate() * G[size_t(b)].r).normalized() : G[size_t(b)].r;
    };
    for (const NodeConstraint& c : av.constraints) {
        const Bone& dst = av.bones[size_t(c.dst)];
        Xform parent = dst.parent >= 0 ? G[size_t(dst.parent)] : Xform();
        Quat dstRest = dst.restLocal.r;
        Quat target = dstRest;
        if (c.type == NodeConstraint::Rotation || c.type == NodeConstraint::Roll) {
            Quat srcRest = av.bones[size_t(c.src)].restLocal.r;
            Quat delta = (srcRest.conjugate() * localRot(c.src)).normalized();
            if (c.type == NodeConstraint::Rotation) {
                target = dstRest * slerp(Quat(), delta, c.weight);
            } else {
                Quat inParent = srcRest * delta * srcRest.conjugate();
                Quat inDst = (dstRest.conjugate() * inParent * dstRest).normalized();
                Vec3 to = inDst.rotate(c.axis);
                Quat swing = fromTo(c.axis, to);
                Quat twist = (swing.conjugate() * inDst).normalized();
                target = dstRest * slerp(Quat(), twist, c.weight);
            }
        } else {  // Aim
            Vec3 pos = parent.apply(dst.restLocal.t);
            Vec3 from = (parent.r * dstRest).rotate(c.axis);
            Vec3 to = G[size_t(c.src)].t - pos;
            if (length(to) > 1e-6f) {
                Quat ft = fromTo(from, to);
                Quat aimed = (parent.r.conjugate() * ft * parent.r * dstRest).normalized();
                target = slerp(dstRest, aimed, c.weight);
            }
        }
        G[size_t(c.dst)] = parent * Xform(target.normalized(), dst.restLocal.t);
        // Non-humanoid descendants (sleeve / twist helpers) follow their new parent.
        std::vector<int> stack(children[size_t(c.dst)].begin(), children[size_t(c.dst)].end());
        while (!stack.empty()) {
            int b = stack.back();
            stack.pop_back();
            if (av.bones[size_t(b)].human >= 0) continue;
            G[size_t(b)] = G[size_t(av.bones[size_t(b)].parent)] * av.bones[size_t(b)].restLocal;
            for (int ch : children[size_t(b)]) stack.push_back(ch);
        }
    }
}

bool loadVrmFile(const std::string& path, Avatar& out, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { error = "cannot open " + path; return false; }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return loadVrmMemory(data, out, error);
}

bool loadVrmMemory(const std::vector<uint8_t>& data, Avatar& av, std::string& error) {
    av = Avatar();
    av.human.fill(-1);
    Glb g;
    if (!parseGlb(data, g, error)) return false;
    try {
        const Json& J = g.json;
        const Json& ext = J["extensions"];
        if (ext.has("VRMC_vrm")) av.vrmVersion = 1;
        else if (ext.has("VRM")) av.vrmVersion = 0;
        else { error = "file is glTF but has no VRM extension (export it as .vrm from VRoid Studio)"; return false; }

        // ---------------------------------------------------------- skeleton
        const Json& nodes = J["nodes"];
        size_t nn = nodes.size();
        if (nn == 0 || nn > 65535) { error = "unsupported node count"; return false; }
        av.bones.resize(nn);
        std::vector<Mat4> localM(nn), globalM(nn);
        for (size_t i = 0; i < nn; ++i) {
            av.bones[i].name = nodes[i]["name"].str("node" + std::to_string(i));
            av.bones[i].restLocal = nodeLocal(nodes[i], localM[i]);
        }
        for (size_t i = 0; i < nn; ++i)
            for (auto& c : nodes[i]["children"].items()) {
                size_t ci = size_t(c.i());
                if (ci < nn && ci != i) av.bones[ci].parent = int(i);
            }
        // Parent-first order (DFS from roots); guards against cycles.
        std::vector<char> visited(nn, 0);
        std::function<void(int)> visit = [&](int b) {
            if (visited[size_t(b)]) return;
            visited[size_t(b)] = 1;
            av.boneOrder.push_back(b);
            for (auto& c : nodes[size_t(b)]["children"].items())
                if (size_t(c.i()) < nn && av.bones[size_t(c.i())].parent == b) visit(c.i());
        };
        for (size_t i = 0; i < nn; ++i)
            if (av.bones[i].parent < 0) visit(int(i));
        for (int b : av.boneOrder) {
            int p = av.bones[size_t(b)].parent;
            globalM[size_t(b)] = p >= 0 ? globalM[size_t(p)] * localM[size_t(b)] : localM[size_t(b)];
        }

        // ---------------------------------------------------------- humanoid
        if (av.vrmVersion == 1) {
            const Json& hb = ext["VRMC_vrm"]["humanoid"]["humanBones"];
            for (auto& kv : hb.members()) {
                int h = humanBoneFromName(kv.first);
                int node = kv.second["node"].i(-1);
                if (h >= 0 && node >= 0 && size_t(node) < nn) av.human[size_t(h)] = node;
            }
            av.title = ext["VRMC_vrm"]["meta"]["name"].str();
        } else {
            for (auto& e : ext["VRM"]["humanoid"]["humanBones"].items()) {
                std::string name = e["bone"].str();
                int h = (name == "leftThumbProximal" || name == "rightThumbProximal") ? humanBoneFromName(name + "@0") : humanBoneFromName(name);
                int node = e["node"].i(-1);
                if (h >= 0 && node >= 0 && size_t(node) < nn) av.human[size_t(h)] = node;
            }
            av.title = ext["VRM"]["meta"]["title"].str();
        }
        for (int k = 0; k < kHumanBoneCount; ++k)
            if (av.human[size_t(k)] >= 0) av.bones[size_t(av.human[size_t(k)])].human = k;
        for (HB req : {HB::Hips, HB::Spine, HB::Head, HB::LeftUpperLeg, HB::RightUpperLeg, HB::LeftUpperArm, HB::RightUpperArm})
            if (av.human[size_t(req)] < 0) { error = std::string("VRM humanoid is missing required bone ") + humanBoneName(req); return false; }

        readImages(g, av);
        readMaterials(g, av);

        // ---------------------------------------------------------- meshes
        std::map<std::pair<int, int>, int> morphIds;  // (mesh, target) -> morph
        const Json& meshes = J["meshes"];
        const Json& skins = J["skins"];
        for (size_t ni = 0; ni < nn; ++ni) {
            const Json& node = nodes[ni];
            if (!node.has("mesh")) continue;
            int meshIdx = node["mesh"].i();
            const Json& mesh = meshes[size_t(meshIdx)];
            std::string meshName = mesh["name"].str("mesh" + std::to_string(meshIdx));
            const Json& targetNames = mesh["extras"]["targetNames"];

            // Joint matrices for baking into rest pose.
            std::vector<Mat4> jointMats;
            std::vector<int> jointNodes;
            if (node.has("skin")) {
                const Json& skin = skins[size_t(node["skin"].i())];
                for (auto& j : skin["joints"].items()) jointNodes.push_back(j.i());
                std::vector<float> ibm;
                if (skin.has("inverseBindMatrices")) {
                    int c; size_t cnt;
                    ibm = readFloats(g, skin["inverseBindMatrices"].i(), c, cnt);
                }
                for (size_t j = 0; j < jointNodes.size(); ++j) {
                    Mat4 ib = ibm.size() >= (j + 1) * 16 ? Mat4::fromArrayColumnMajor(&ibm[j * 16]) : Mat4::identity();
                    jointMats.push_back(globalM[size_t(jointNodes[j])] * ib);
                }
            }

            const Json& prims = mesh["primitives"];
            for (size_t pi = 0; pi < prims.size(); ++pi) {
                const Json& prim = prims[pi];
                if (prim["mode"].i(4) != 4) continue;
                const Json& attr = prim["attributes"];
                if (!attr.has("POSITION")) continue;
                int c; size_t vcount;
                std::vector<float> pos = readFloats(g, attr["POSITION"].i(), c, vcount);
                std::vector<float> nrm, uv, jnt, wgt;
                size_t cnt;
                int nc = 0, uc = 0, jc = 0, wc = 0;
                if (attr.has("NORMAL")) nrm = readFloats(g, attr["NORMAL"].i(), nc, cnt);
                if (attr.has("TEXCOORD_0")) uv = readFloats(g, attr["TEXCOORD_0"].i(), uc, cnt);
                bool skinned = !jointMats.empty() && attr.has("JOINTS_0") && attr.has("WEIGHTS_0");
                if (skinned) {
                    jnt = readFloats(g, attr["JOINTS_0"].i(), jc, cnt);
                    wgt = readFloats(g, attr["WEIGHTS_0"].i(), wc, cnt);
                }
                uint32_t base = uint32_t(av.vertices.size());
                std::vector<Mat4> vertMat;  // per-vertex rest skin matrix (for morph deltas)
                vertMat.reserve(vcount);
                for (size_t v = 0; v < vcount; ++v) {
                    Vertex vx;
                    Vec3 p{pos[v * 3], pos[v * 3 + 1], pos[v * 3 + 2]};
                    Vec3 n = nrm.size() >= (v + 1) * 3 ? Vec3{nrm[v * 3], nrm[v * 3 + 1], nrm[v * 3 + 2]} : Vec3{0, 1, 0};
                    if (uv.size() >= (v + 1) * 2) { vx.uv[0] = uv[v * 2]; vx.uv[1] = uv[v * 2 + 1]; }
                    Mat4 M;
                    if (skinned) {
                        float wsum = 0;
                        for (int k = 0; k < 4; ++k) wsum += wgt[v * 4 + k];
                        if (wsum <= 0) wsum = 1;
                        for (int r = 0; r < 4; ++r) for (int cc = 0; cc < 4; ++cc) M.m[r][cc] = 0;
                        for (int k = 0; k < 4; ++k) {
                            size_t ji = size_t(jnt[v * 4 + k]);
                            float w = wgt[v * 4 + k] / wsum;
                            if (ji >= jointNodes.size()) { w = 0; ji = 0; }
                            vx.joints[k] = uint16_t(jointNodes[ji]);
                            vx.weights[k] = w;
                            for (int r = 0; r < 4; ++r) for (int cc = 0; cc < 4; ++cc) M.m[r][cc] += jointMats[ji].m[r][cc] * w;
                        }
                    } else {
                        M = globalM[ni];
                        vx.joints[0] = uint16_t(ni);
                        vx.weights[0] = 1; vx.weights[1] = vx.weights[2] = vx.weights[3] = 0;
                    }
                    vx.pos = M.transformPoint(p);
                    vx.normal = normalize(M.transformDir(n));
                    vertMat.push_back(M);
                    av.vertices.push_back(vx);
                }
                Primitive out;
                out.material = std::min<int>(prim["material"].i(0), int(av.materials.size()) - 1);
                out.meshName = meshName;
                out.node = int(ni);
                out.indexStart = uint32_t(av.indices.size());
                if (prim.has("indices")) {
                    int ic; size_t icount;
                    std::vector<float> idx = readFloats(g, prim["indices"].i(), ic, icount);
                    for (float f : idx) {
                        uint32_t i = uint32_t(f);
                        av.indices.push_back(base + (i < vcount ? i : 0));
                    }
                } else {
                    for (uint32_t i = 0; i < vcount; ++i) av.indices.push_back(base + i);
                }
                out.indexCount = uint32_t(av.indices.size()) - out.indexStart;
                av.primitives.push_back(out);

                // Morph targets: one Morph per (mesh, target), shared by all primitives.
                const Json& targets = prim["targets"];
                for (size_t ti = 0; ti < targets.size(); ++ti) {
                    auto key = std::make_pair(meshIdx, int(ti));
                    int id;
                    auto mit = morphIds.find(key);
                    if (mit == morphIds.end()) {
                        id = int(av.morphs.size());
                        morphIds[key] = id;
                        Morph m;
                        m.name = meshName + "/" + (targetNames[ti].isString() ? targetNames[ti].str() : std::to_string(ti));
                        av.morphs.push_back(m);
                    } else {
                        id = mit->second;
                    }
                    const Json& t = targets[ti];
                    std::vector<float> dp, dn;
                    int dc;
                    size_t dcount;
                    if (t.has("POSITION")) dp = readFloats(g, t["POSITION"].i(), dc, dcount);
                    if (t.has("NORMAL")) dn = readFloats(g, t["NORMAL"].i(), dc, dcount);
                    for (size_t v = 0; v < vcount; ++v) {
                        Vec3 d = dp.size() >= (v + 1) * 3 ? Vec3{dp[v * 3], dp[v * 3 + 1], dp[v * 3 + 2]} : Vec3{};
                        Vec3 e = dn.size() >= (v + 1) * 3 ? Vec3{dn[v * 3], dn[v * 3 + 1], dn[v * 3 + 2]} : Vec3{};
                        if (dot(d, d) < 1e-14f && dot(e, e) < 1e-10f) continue;
                        av.morphs[size_t(id)].deltas.push_back({base + uint32_t(v), vertMat[v].transformDir(d), vertMat[v].transformDir(e)});
                    }
                }
            }
        }
        if (av.vertices.empty()) { error = "VRM contains no triangle meshes"; return false; }

        // ---------------------------------------------------------- expressions
        auto morphFor = [&](int mesh, int index) -> int {
            auto it = morphIds.find({mesh, index});
            return it == morphIds.end() ? -1 : it->second;
        };
        if (av.vrmVersion == 1) {
            const Json& ex = ext["VRMC_vrm"]["expressions"];
            for (const char* group : {"preset", "custom"})
                for (auto& kv : ex[group].members()) {
                    std::vector<ExpressionBind> binds;
                    for (auto& b : kv.second["morphTargetBinds"].items()) {
                        int node = b["node"].i(-1);
                        if (node < 0 || size_t(node) >= nn || !nodes[size_t(node)].has("mesh")) continue;
                        int m = morphFor(nodes[size_t(node)]["mesh"].i(), b["index"].i());
                        if (m >= 0) binds.push_back({m, b["weight"].f(1.0f)});
                    }
                    av.expressions[kv.first] = binds;
                }
        } else {
            for (auto& grp : ext["VRM"]["blendShapeMaster"]["blendShapeGroups"].items()) {
                std::string name = vrm0ExpressionName(grp["presetName"].str());
                if (name.empty()) name = grp["name"].str();
                if (name.empty()) continue;
                std::vector<ExpressionBind> binds;
                for (auto& b : grp["binds"].items()) {
                    int m = morphFor(b["mesh"].i(), b["index"].i());
                    if (m >= 0) binds.push_back({m, b["weight"].f(100.0f) / 100.0f});
                }
                if (!binds.empty() || !av.expressions.count(name)) av.expressions[name] = binds;
            }
        }

        av.recomputeRestGlobals();

        // ---------------------------------------------------------- spring bones
        auto tailFor = [&](int b) -> Vec3 {
            // First child's local offset, or a virtual 7cm tail continuing the parent->bone direction.
            for (auto& c : nodes[size_t(b)]["children"].items())
                if (size_t(c.i()) < nn) return av.bones[size_t(c.i())].restLocal.t;
            const Bone& bone = av.bones[size_t(b)];
            Vec3 dirWorld = bone.parent >= 0 ? normalize(bone.restGlobal.t - av.bones[size_t(bone.parent)].restGlobal.t) : Vec3{0, 1, 0};
            if (length(dirWorld) < 0.5f) dirWorld = {0, -1, 0};
            return bone.restGlobal.r.conjugate().rotate(dirWorld * 0.07f);
        };
        if (av.vrmVersion == 1) {
            const Json& sb = ext["VRMC_springBone"];
            for (auto& c : sb["colliders"].items()) {
                SpringCollider col;
                col.bone = c["node"].i(-1);
                const Json& sh = c["shape"];
                const Json& s = sh.has("capsule") ? sh["capsule"] : sh["sphere"];
                float o[3] = {0, 0, 0}, t[3] = {0, 0, 0};
                jsonFloats(s["offset"], o, 3);
                col.offset = {o[0], o[1], o[2]};
                col.capsule = sh.has("capsule");
                if (col.capsule && jsonFloats(s["tail"], t, 3)) col.tail = {t[0], t[1], t[2]};
                else col.tail = col.offset;
                col.radius = s["radius"].f(0);
                av.colliders.push_back(col);
            }
            std::vector<std::vector<int>> groups;
            for (auto& gr : sb["colliderGroups"].items()) {
                std::vector<int> ids;
                for (auto& c : gr["colliders"].items()) ids.push_back(c.i());
                groups.push_back(ids);
            }
            for (auto& s : sb["springs"].items()) {
                SpringChain ch;
                const Json& js = s["joints"];
                for (size_t k = 0; k < js.size(); ++k) {
                    int node = js[k]["node"].i(-1);
                    if (node < 0 || size_t(node) >= nn) continue;
                    SpringJoint j;
                    j.bone = node;
                    if (k + 1 < js.size()) {
                        int tailNode = js[k + 1]["node"].i(-1);
                        if (tailNode < 0 || size_t(tailNode) >= nn || av.bones[size_t(tailNode)].parent != node) continue;
                        j.tailLocal = av.bones[size_t(tailNode)].restLocal.t;
                    } else {
                        bool hasChild = nodes[size_t(node)]["children"].size() > 0;
                        if (!hasChild && k > 0) continue;  // terminal joint is only a tail in VRM 1.0
                        j.tailLocal = tailFor(node);
                    }
                    j.hitRadius = js[k]["hitRadius"].f(0.0f);
                    j.stiffness = js[k]["stiffness"].f(1.0f);
                    j.gravityPower = js[k]["gravityPower"].f(0.0f);
                    float gd[3] = {0, -1, 0};
                    jsonFloats(js[k]["gravityDir"], gd, 3);
                    j.gravityDir = normalize({gd[0], gd[1], gd[2]});
                    j.drag = js[k]["dragForce"].f(0.5f);
                    ch.joints.push_back(j);
                }
                for (auto& gi : s["colliderGroups"].items())
                    if (size_t(gi.i()) < groups.size())
                        for (int id : groups[size_t(gi.i())]) ch.colliders.push_back(id);
                if (!ch.joints.empty()) av.springs.push_back(ch);
            }
        } else {
            const Json& sa = ext["VRM"]["secondaryAnimation"];
            std::vector<std::vector<int>> groups;
            for (auto& gr : sa["colliderGroups"].items()) {
                std::vector<int> ids;
                for (auto& c : gr["colliders"].items()) {
                    SpringCollider col;
                    col.bone = gr["node"].i(-1);
                    // VRM 0.x stores offsets in Unity's left-handed space.
                    col.offset = {c["offset"]["x"].f(), c["offset"]["y"].f(), -c["offset"]["z"].f()};
                    col.tail = col.offset;
                    col.radius = c["radius"].f(0);
                    ids.push_back(int(av.colliders.size()));
                    av.colliders.push_back(col);
                }
                groups.push_back(ids);
            }
            for (auto& bg : sa["boneGroups"].items()) {
                SpringChain ch;
                SpringJoint proto;
                proto.stiffness = bg["stiffiness"].f(bg["stiffness"].f(1.0f));
                proto.gravityPower = bg["gravityPower"].f(0.0f);
                proto.gravityDir = normalize({bg["gravityDir"]["x"].f(0), bg["gravityDir"]["y"].f(-1), -bg["gravityDir"]["z"].f(0)});
                if (length(proto.gravityDir) < 0.5f) proto.gravityDir = {0, -1, 0};
                proto.drag = bg["dragForce"].f(0.4f);
                proto.hitRadius = bg["hitRadius"].f(0.02f);
                std::function<void(int)> add = [&](int b) {
                    SpringJoint j = proto;
                    j.bone = b;
                    j.tailLocal = tailFor(b);
                    ch.joints.push_back(j);
                    for (auto& c : nodes[size_t(b)]["children"].items())
                        if (size_t(c.i()) < nn) add(c.i());
                };
                for (auto& r : bg["bones"].items())
                    if (r.i(-1) >= 0 && size_t(r.i()) < nn) add(r.i());
                for (auto& gi : bg["colliderGroups"].items())
                    if (size_t(gi.i()) < groups.size())
                        for (int id : groups[size_t(gi.i())]) ch.colliders.push_back(id);
                if (!ch.joints.empty()) av.springs.push_back(ch);
            }
        }

        // ---------------------------------------------------------- node constraints (VRM 1.0)
        std::vector<int> rank(nn, 0);
        for (size_t k = 0; k < av.boneOrder.size(); ++k) rank[size_t(av.boneOrder[k])] = int(k);
        for (size_t i = 0; i < nn; ++i) {
            const Json& c = nodes[i]["extensions"]["VRMC_node_constraint"]["constraint"];
            if (!c.isObject()) continue;
            NodeConstraint nc;
            nc.dst = int(i);
            const Json* body = nullptr;
            if (c.has("roll")) { nc.type = NodeConstraint::Roll; body = &c["roll"]; }
            else if (c.has("aim")) { nc.type = NodeConstraint::Aim; body = &c["aim"]; }
            else if (c.has("rotation")) { nc.type = NodeConstraint::Rotation; body = &c["rotation"]; }
            if (!body) continue;
            nc.src = (*body)["source"].i(-1);
            if (nc.src < 0 || size_t(nc.src) >= nn || nc.src == nc.dst) continue;
            nc.weight = std::min(1.0f, std::max(0.0f, (*body)["weight"].f(1.0f)));
            std::string ax = nc.type == NodeConstraint::Roll ? (*body)["rollAxis"].str("X") : (*body)["aimAxis"].str("PositiveX");
            float sign = ax.rfind("Negative", 0) == 0 ? -1.0f : 1.0f;
            char a = ax.empty() ? 'X' : ax.back();
            nc.axis = a == 'Y' ? Vec3{0, sign, 0} : a == 'Z' ? Vec3{0, 0, sign} : Vec3{sign, 0, 0};
            av.constraints.push_back(nc);
        }
        std::sort(av.constraints.begin(), av.constraints.end(),
                  [&](const NodeConstraint& a, const NodeConstraint& b) { return rank[size_t(a.dst)] < rank[size_t(b.dst)]; });
    } catch (const std::exception& e) {
        error = std::string("failed to read VRM: ") + e.what();
        return false;
    }
    return true;
}

}  // namespace i2v
