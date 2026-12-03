// Unit tests for the platform-independent core. Run: ctest / ./i2v_tests
// Optional: I2V_SAMPLE_VRMS="a.vrm;b.vrm" also loads and fits real avatars.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "Avatar.h"
#include "BoneMap.h"
#include "Json.h"
#include "LayoutProbe.h"
#include "ReferenceSkeleton.h"
#include "Profile.h"
#include "Retarget.h"
#include "SteamLocator.h"
#include "Visemes.h"

using namespace i2v;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) { ++g_failed; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)
#define CHECK_NEAR(a, b, tol)                                                                                   \
    do {                                                                                                        \
        ++g_checks;                                                                                             \
        double _a = (a), _b = (b);                                                                              \
        if (!(std::fabs(_a - _b) <= (tol))) {                                                                   \
            ++g_failed;                                                                                         \
            std::printf("  FAIL %s:%d: %s = %g, expected %g (tol %g)\n", __FILE__, __LINE__, #a, _a, _b, double(tol)); \
        }                                                                                                       \
    } while (0)

// ------------------------------------------------------------ synthetic VRM
struct Joint { const char* name; const char* human; int parent; Vec3 pos; };  // pos: global, Y-up metres, facing +Z

static std::vector<Joint> humanoidJoints(float height, float armDrop /*0 = T-pose*/, float legScale) {
    float s = height / 1.6f;
    auto P = [&](float x, float y, float z) { return Vec3{x * s, y * s, z * s}; };
    std::vector<Joint> j = {
        {"Root", nullptr, -1, P(0, 0, 0)},
        {"J_Hips", "hips", 0, P(0, 0.85f * legScale, 0)},
        {"J_Spine", "spine", 1, P(0, 0.95f * legScale, 0)},
        {"J_Chest", "chest", 2, P(0, 1.10f * legScale, 0)},
        {"J_Neck", "neck", 3, P(0, 1.35f * legScale, 0)},
        {"J_Head", "head", 4, P(0, 1.42f * legScale, 0)},
    };
    for (int side = 0; side < 2; ++side) {
        float sx = side == 0 ? 1.0f : -1.0f;  // glTF: +X is the avatar's left
        const char* pre = side == 0 ? "left" : "right";
        auto H = [&](const char* b) { static std::string buf[64]; static int k = 0; buf[k % 64] = std::string(pre) + b; return buf[k++ % 64].c_str(); };
        int base = int(j.size());
        float shY = 1.30f * legScale;
        j.push_back({side ? "J_R_Shoulder" : "J_L_Shoulder", H("Shoulder"), 3, P(0.05f * sx, shY, 0)});
        j.push_back({side ? "J_R_UpperArm" : "J_L_UpperArm", H("UpperArm"), base, P(0.15f * sx, shY, 0)});
        j.push_back({side ? "J_R_LowerArm" : "J_L_LowerArm", H("LowerArm"), base + 1, P((0.15f + 0.25f * std::cos(armDrop)) * sx, shY - 0.25f * std::sin(armDrop), 0)});
        j.push_back({side ? "J_R_Hand" : "J_L_Hand", H("Hand"), base + 2, P((0.15f + 0.5f * std::cos(armDrop)) * sx, shY - 0.5f * std::sin(armDrop), 0)});
        j.push_back({side ? "J_R_Index1" : "J_L_Index1", H("MiddleProximal"), base + 3, P((0.15f + 0.58f * std::cos(armDrop)) * sx, shY - 0.58f * std::sin(armDrop), 0)});
        int leg = int(j.size());
        j.push_back({side ? "J_R_UpperLeg" : "J_L_UpperLeg", H("UpperLeg"), 1, P(0.09f * sx, 0.82f * legScale, 0)});
        j.push_back({side ? "J_R_LowerLeg" : "J_L_LowerLeg", H("LowerLeg"), leg, P(0.09f * sx, 0.45f * legScale, 0)});
        j.push_back({side ? "J_R_Foot" : "J_L_Foot", H("Foot"), leg + 1, P(0.09f * sx, 0.08f, 0)});
        j.push_back({side ? "J_R_Toes" : "J_L_Toes", H("Toes"), leg + 2, P(0.09f * sx, 0.02f, 0.12f)});
    }
    j.push_back({"J_Hair1", nullptr, 5, P(0, 1.50f * legScale, -0.08f)});
    j.push_back({"J_Hair2", nullptr, int(j.size()) - 1, P(0, 1.35f * legScale, -0.12f)});
    return j;
}

struct GlbBuilder {
    std::vector<uint8_t> bin;
    Json json = Json::object();
    int addView(const void* data, size_t len) {
        while (bin.size() % 4) bin.push_back(0);
        size_t off = bin.size();
        bin.insert(bin.end(), (const uint8_t*)data, (const uint8_t*)data + len);
        Json v = Json::object();
        v.set("buffer", 0);
        v.set("byteOffset", Json(size_t(off)));
        v.set("byteLength", Json(size_t(len)));
        json.at("bufferViews").push(v);
        return int(json["bufferViews"].size()) - 1;
    }
    int addAccessor(const void* data, size_t count, int compType, const char* type, size_t elemSize) {
        int view = addView(data, count * elemSize);
        Json a = Json::object();
        a.set("bufferView", view);
        a.set("componentType", compType);
        a.set("count", Json(count));
        a.set("type", type);
        json.at("accessors").push(a);
        return int(json["accessors"].size()) - 1;
    }
    std::vector<uint8_t> finish() {
        Json b = Json::object();
        b.set("byteLength", Json(bin.size()));
        Json bufs = Json::array();
        bufs.push(b);
        json.set("buffers", bufs);
        std::string js = json.dump(0);
        while (js.size() % 4) js += ' ';
        while (bin.size() % 4) bin.push_back(0);
        std::vector<uint8_t> out;
        auto w32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) out.push_back(uint8_t(v >> (8 * k))); };
        out.insert(out.end(), {'g', 'l', 'T', 'F'});
        w32(2);
        w32(uint32_t(12 + 8 + js.size() + 8 + bin.size()));
        w32(uint32_t(js.size()));
        w32(0x4E4F534A);
        out.insert(out.end(), js.begin(), js.end());
        w32(uint32_t(bin.size()));
        w32(0x004E4942);
        out.insert(out.end(), bin.begin(), bin.end());
        return out;
    }
};

// Builds a VRM (v1, or v0 which faces -Z) with one skinned vertex cluster per joint,
// a face morph target used by the "aa" expression and a two-joint hair spring.
static std::vector<uint8_t> makeVrm(int version, float height, float armDrop, float legScale) {
    auto joints = humanoidJoints(height, armDrop, legScale);
    float flip = version == 0 ? -1.0f : 1.0f;  // VRM0 faces -Z: rotate 180 deg about Y
    for (auto& j : joints) j.pos = {j.pos.x * flip, j.pos.y, j.pos.z * flip};
    GlbBuilder g;
    Json nodes = Json::array();
    for (size_t i = 0; i < joints.size(); ++i) {
        Json n = Json::object();
        n.set("name", joints[i].name);
        Vec3 parent = joints[i].parent >= 0 ? joints[size_t(joints[i].parent)].pos : Vec3{};
        Vec3 t = joints[i].pos - parent;
        float tv[3] = {t.x, t.y, t.z};
        n.set("translation", jsonFromFloats(tv, 3));
        Json ch = Json::array();
        for (size_t k = 0; k < joints.size(); ++k) if (joints[k].parent == int(i)) ch.push(Json(k));
        if (ch.size()) n.set("children", ch);
        nodes.push(n);
    }
    // Mesh: a small triangle at each joint, rigidly weighted to it.
    std::vector<float> pos, nrm, wgt;
    std::vector<uint16_t> jnt;
    std::vector<uint16_t> idx;
    for (size_t i = 0; i < joints.size(); ++i) {
        Vec3 p = joints[i].pos;
        for (int k = 0; k < 3; ++k) {
            pos.insert(pos.end(), {p.x + (k == 1 ? 0.02f : 0), p.y + (k == 2 ? 0.02f : 0), p.z});
            nrm.insert(nrm.end(), {0, 0, 1});
            jnt.insert(jnt.end(), {uint16_t(i), 0, 0, 0});
            wgt.insert(wgt.end(), {1, 0, 0, 0});
            idx.push_back(uint16_t(i * 3 + k));
        }
    }
    size_t nv = pos.size() / 3;
    std::vector<float> morph(pos.size(), 0.0f);
    size_t headV = 5 * 3;  // first vertex of the head triangle
    morph[headV * 3 + 1] = -0.01f;
    int aPos = g.addAccessor(pos.data(), nv, 5126, "VEC3", 12);
    int aNrm = g.addAccessor(nrm.data(), nv, 5126, "VEC3", 12);
    int aJnt = g.addAccessor(jnt.data(), nv, 5123, "VEC4", 8);
    int aWgt = g.addAccessor(wgt.data(), nv, 5126, "VEC4", 16);
    int aIdx = g.addAccessor(idx.data(), idx.size(), 5123, "SCALAR", 2);
    int aMorph = g.addAccessor(morph.data(), nv, 5126, "VEC3", 12);
    std::vector<float> ibm;
    for (auto& j : joints) {
        float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -j.pos.x, -j.pos.y, -j.pos.z, 1};
        ibm.insert(ibm.end(), m, m + 16);
    }
    int aIbm = g.addAccessor(ibm.data(), joints.size(), 5126, "MAT4", 64);

    Json meshNode = Json::object();
    meshNode.set("name", "Body");
    meshNode.set("mesh", 0);
    meshNode.set("skin", 0);
    nodes.push(meshNode);
    g.json.set("nodes", nodes);
    Json scene = Json::object();
    Json sn = Json::array();
    sn.push(Json(0));
    sn.push(Json(joints.size()));
    scene.set("nodes", sn);
    Json scenes = Json::array();
    scenes.push(scene);
    g.json.set("scenes", scenes);

    Json prim = Json::object();
    Json attr = Json::object();
    attr.set("POSITION", aPos);
    attr.set("NORMAL", aNrm);
    attr.set("JOINTS_0", aJnt);
    attr.set("WEIGHTS_0", aWgt);
    prim.set("attributes", attr);
    prim.set("indices", aIdx);
    prim.set("material", 0);
    Json tg = Json::object();
    tg.set("POSITION", aMorph);
    Json tgs = Json::array();
    tgs.push(tg);
    prim.set("targets", tgs);
    Json prims = Json::array();
    prims.push(prim);
    Json mesh = Json::object();
    mesh.set("name", "Body");
    mesh.set("primitives", prims);
    Json meshes = Json::array();
    meshes.push(mesh);
    g.json.set("meshes", meshes);

    Json skin = Json::object();
    Json sj = Json::array();
    for (size_t i = 0; i < joints.size(); ++i) sj.push(Json(i));
    skin.set("joints", sj);
    skin.set("inverseBindMatrices", aIbm);
    Json skins = Json::array();
    skins.push(skin);
    g.json.set("skins", skins);

    Json mats = Json::array();
    for (const char* name : {"Body_00_SKIN", "Tops_01_CLOTH"}) {
        Json m = Json::object();
        m.set("name", name);
        if (version == 1) {
            Json mt = Json::object();
            float shade[3] = {0.5f, 0.4f, 0.4f};
            mt.set("shadeColorFactor", jsonFromFloats(shade, 3));
            Json ex = Json::object();
            ex.set("VRMC_materials_mtoon", mt);
            m.set("extensions", ex);
        }
        mats.push(m);
    }
    g.json.set("materials", mats);

    Json ext = Json::object();
    if (version == 1) {
        Json vrm = Json::object();
        vrm.set("specVersion", "1.0");
        Json hb = Json::object();
        for (size_t i = 0; i < joints.size(); ++i)
            if (joints[i].human) { Json e = Json::object(); e.set("node", Json(i)); hb.set(joints[i].human, e); }
        Json hum = Json::object();
        hum.set("humanBones", hb);
        vrm.set("humanoid", hum);
        Json bind = Json::object();
        bind.set("node", Json(joints.size()));
        bind.set("index", 0);
        bind.set("weight", 1.0);
        Json binds = Json::array();
        binds.push(bind);
        Json aa = Json::object();
        aa.set("morphTargetBinds", binds);
        Json preset = Json::object();
        preset.set("aa", aa);
        Json exprs = Json::object();
        exprs.set("preset", preset);
        vrm.set("expressions", exprs);
        ext.set("VRMC_vrm", vrm);
        Json sb = Json::object();
        Json spring = Json::object();
        Json js = Json::array();
        for (size_t k = joints.size() - 2; k < joints.size(); ++k) {
            Json jj = Json::object();
            jj.set("node", Json(k));
            jj.set("stiffness", 1.0);
            jj.set("gravityPower", 0.5);
            js.push(jj);
        }
        spring.set("joints", js);
        Json springs = Json::array();
        springs.push(spring);
        sb.set("springs", springs);
        ext.set("VRMC_springBone", sb);
    } else {
        Json vrm = Json::object();
        Json hbs = Json::array();
        for (size_t i = 0; i < joints.size(); ++i)
            if (joints[i].human) {
                Json e = Json::object();
                std::string n = joints[i].human;
                e.set("bone", n);
                e.set("node", Json(i));
                hbs.push(e);
            }
        Json hum = Json::object();
        hum.set("humanBones", hbs);
        vrm.set("humanoid", hum);
        Json bind = Json::object();
        bind.set("mesh", 0);
        bind.set("index", 0);
        bind.set("weight", 100);
        Json binds = Json::array();
        binds.push(bind);
        Json grp = Json::object();
        grp.set("presetName", "a");
        grp.set("binds", binds);
        Json groups = Json::array();
        groups.push(grp);
        Json bsm = Json::object();
        bsm.set("blendShapeGroups", groups);
        vrm.set("blendShapeMaster", bsm);
        Json bg = Json::object();
        bg.set("stiffiness", 1.0);
        Json bones = Json::array();
        bones.push(Json(joints.size() - 2));
        bg.set("bones", bones);
        Json bgs = Json::array();
        bgs.push(bg);
        Json sa = Json::object();
        sa.set("boneGroups", bgs);
        vrm.set("secondaryAnimation", sa);
        ext.set("VRM", vrm);
    }
    g.json.set("extensions", ext);
    Json asset = Json::object();
    asset.set("version", "2.0");
    g.json.set("asset", asset);
    return g.finish();
}

// ------------------------------------------------------------ synthetic game skeleton
// Unreal-like: Z up, centimetres, character facing +Y in component space, A-pose,
// different proportions and arbitrary bone-local frames.
struct GameRig {
    GameSkeleton skel;
    std::vector<Xform> restLocal;
    std::vector<Quat> frameOffset;
};

static GameRig makeGameRig(unsigned seed) {
    auto j = humanoidJoints(1.85f, 0.75f /*~43 deg A-pose*/, 1.08f);
    static const char* names[] = {"Root", "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Neck", "Bip01 Head"};
    std::vector<std::string> nm;
    for (size_t i = 0; i < j.size(); ++i) {
        if (i < 6) { nm.push_back(names[i]); continue; }
        std::string s = j[i].name;  // J_L_UpperArm -> Bip01 L UpperArm
        std::string side = s.find("_L_") != std::string::npos ? "L" : s.find("_R_") != std::string::npos ? "R" : "";
        std::string part = s.substr(s.find_last_of('_') + 1);
        if (part == "UpperArm") part = "UpperArm";
        if (part == "LowerArm") part = "Forearm";
        if (part == "UpperLeg") part = "Thigh";
        if (part == "LowerLeg") part = "Calf";
        if (part == "Toes") part = "Toe0";
        if (part == "Index1") part = "Finger2";
        if (part == "Shoulder") part = "Clavicle";
        nm.push_back(side.empty() ? "Bip01 " + part : "Bip01 " + side + " " + part);
    }
    GameRig rig;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-1, 1);
    // glTF (x left, y up, z fwd) -> component space with character facing +Y, Z up, cm.
    auto conv = [](const Vec3& v) { return Vec3{-v.x * 100.0f, v.z * 100.0f, v.y * 100.0f}; };
    size_t n = j.size();
    rig.skel.names = nm;
    rig.skel.parents.resize(n);
    rig.skel.restGlobal.resize(n);
    for (size_t i = 0; i < n; ++i) {
        rig.skel.parents[i] = j[i].parent;
        Quat frame = Quat::axisAngle({u(rng), u(rng), u(rng)}, u(rng) * 3.0f);  // arbitrary bone axes
        rig.skel.restGlobal[i] = {frame, conv(j[i].pos)};
    }
    rig.restLocal.resize(n);
    for (size_t i = 0; i < n; ++i) {
        int p = rig.skel.parents[i];
        rig.restLocal[i] = p >= 0 ? rig.skel.restGlobal[size_t(p)].inverse() * rig.skel.restGlobal[i] : rig.skel.restGlobal[i];
    }
    return rig;
}

static std::vector<Xform> gameFK(const GameRig& rig, const std::vector<Xform>& local) {
    std::vector<Xform> G(local.size());
    for (size_t i = 0; i < local.size(); ++i) {
        int p = rig.skel.parents[i];
        G[i] = p >= 0 ? G[size_t(p)] * local[i] : local[i];
    }
    return G;
}

static const float kUnrealBasis[9] = {0, 0, 1, -1, 0, 0, 0, 1, 0};  // glTF -> Unreal axes

// ------------------------------------------------------------ tests
static void testJson() {
    std::printf("json\n");
    Json j = Json::parse(R"({"a":1.5,"b":[1,2,{"c":"x\u00e9\n"}],"d":true,"e":null})");
    CHECK_NEAR(j["a"].f(), 1.5, 1e-9);
    CHECK(j["b"][2]["c"].str() == "x\xc3\xa9\n");
    CHECK(j["d"].b());
    CHECK(j["e"].isNull());
    Json k = Json::parse(j.dump());
    CHECK(k.dump() == j.dump());
    bool threw = false;
    try { Json::parse("{\"a\":}"); } catch (...) { threw = true; }
    CHECK(threw);
}

static void testVrmLoad(int version) {
    std::printf("vrm load v%d\n", version);
    auto glb = makeVrm(version, 1.55f, 0.0f, 1.0f);
    Avatar av;
    std::string err;
    bool ok = loadVrmMemory(glb, av, err);
    if (!ok) std::printf("  error: %s\n", err.c_str());
    CHECK(ok);
    if (!ok) return;
    CHECK(av.vrmVersion == version);
    CHECK(av.humanBone(HB::Hips) >= 0 && av.humanBone(HB::LeftMiddleProximal) >= 0);
    CHECK(av.materials.size() == 2);
    CHECK(av.expressions.count("aa") && av.expressions["aa"].size() == 1);
    if (av.expressions.count("aa") && !av.expressions["aa"].empty()) CHECK_NEAR(av.expressions["aa"][0].weight, 1.0, 1e-6);
    CHECK(av.morphs.size() == 1 && av.morphs[0].deltas.size() == 1);
    CHECK(av.springs.size() == 1);
    // Vertex baked at the head joint position.
    Vec3 head = av.bones[size_t(av.humanBone(HB::Head))].restGlobal.t;
    CHECK_NEAR(av.vertices[15].pos.y, head.y, 1e-5);
}

// The avatar must keep its own proportions: every bone length in every pose
// equals the original VRM bone length times ONE uniform scale factor.
static void checkProportions(const Avatar& original, const Avatar& fitted, const std::vector<Xform>& G, float scale, const char* what) {
    int hips = fitted.humanBone(HB::Hips);
    float worst = 0;
    std::string worstBone;
    for (size_t b = 0; b < fitted.bones.size(); ++b) {
        int p = fitted.bones[b].parent;
        if (p < 0 || int(b) == hips) continue;  // hips placement is root motion, not a proportion
        float orig = length(original.bones[b].restLocal.t) * 100.0f * scale;  // metres -> cm
        float now = length(G[b].t - G[size_t(p)].t);
        float err = std::fabs(now - orig);
        if (err > worst) { worst = err; worstBone = fitted.bones[b].name; }
    }
    if (worst > 0.05f) std::printf("  proportions (%s): bone '%s' off by %.3f cm\n", what, worstBone.c_str(), worst);
    CHECK(worst <= 0.05f);
}

static void fitAndCheck(Avatar& av, const char* label, bool verbose) {
    const Avatar original = av;
    GameRig rig = makeGameRig(7);
    HumanMap map = autoMapBones(rig.skel.names, rig.skel.parents);
    float basis[9];
    std::memcpy(basis, kUnrealBasis, sizeof basis);
    av.transformBasis(basis, 100.0f);
    std::vector<float> lengthsBefore;
    Retargeter rt;
    RetargetOptions opt;
    FitReport rep;
    std::string err;
    bool ok = rt.setup(av, rig.skel, map, opt, rep, err);
    if (!ok) std::printf("  setup error: %s\n", err.c_str());
    CHECK(ok);
    if (!ok) return;
    if (verbose) std::printf("  %s: scale %.3f avatarH %.1f gameH %.1f legRatio %.3f mapped %d\n", label, rep.scale, rep.avatarHeight, rep.gameHeight, rep.legRatio, rep.mappedBones);

    const Vec3 up{0, 0, 1};
    auto A = [&](const std::vector<Xform>& G, HB b) { return G[size_t(av.humanBone(b))].t; };
    auto Gp = [&](const std::vector<Xform>& G, HB b) { return G[size_t(map[size_t(b)])].t; };

    // Height matches (uniform scale), facing matches.
    std::vector<Xform> AG;
    std::vector<Xform> restPose = rig.skel.restGlobal;
    rt.solve(restPose, AG);
    checkProportions(original, av, AG, rep.scale, "reference pose");
    Vec3 alignedLeftFoot = AG[size_t(av.humanBone(HB::LeftFoot))].t;  // IK keeps feet at the aligned pose
    float ah = skeletonHeight(A(AG, HB::Head), A(AG, HB::LeftFoot), A(AG, HB::RightFoot), up);
    float gh = skeletonHeight(Gp(restPose, HB::Head), Gp(restPose, HB::LeftFoot), Gp(restPose, HB::RightFoot), up);
    CHECK_NEAR(ah, gh, gh * 0.01);
    Vec3 aSide = normalize(A(AG, HB::RightUpperLeg) - A(AG, HB::LeftUpperLeg));
    Vec3 gSide = normalize(Gp(restPose, HB::RightUpperLeg) - Gp(restPose, HB::LeftUpperLeg));
    CHECK(dot(aSide, gSide) > 0.99f);
    // A-pose adopted: avatar upper arm direction equals the game's.
    Vec3 aArm = normalize(A(AG, HB::LeftLowerArm) - A(AG, HB::LeftUpperArm));
    Vec3 gArm = normalize(Gp(restPose, HB::LeftLowerArm) - Gp(restPose, HB::LeftUpperArm));
    CHECK(dot(aArm, gArm) > 0.999f);

    // Bone lengths of the avatar never change (no stretching).
    auto boneLen = [&](const std::vector<Xform>& G, HB a, HB b) { return length(A(G, b) - A(G, a)); };
    float upperArmLen = boneLen(AG, HB::LeftUpperArm, HB::LeftLowerArm);
    float shinLen = boneLen(AG, HB::LeftLowerLeg, HB::LeftFoot);

    // Animate: raise left arm, bend right elbow, twist spine, crouch with planted feet.
    std::vector<Xform> local = rig.restLocal;
    auto rotWorld = [&](int bone, const Quat& qWorld) {
        // Apply a world-space rotation to `bone` by converting to its local frame.
        std::vector<Xform> G = gameFK(rig, local);
        Quat parentR = rig.skel.parents[size_t(bone)] >= 0 ? G[size_t(rig.skel.parents[size_t(bone)])].r : Quat();
        Quat newGlobal = qWorld * G[size_t(bone)].r;
        local[size_t(bone)].r = (parentR.conjugate() * newGlobal).normalized();
    };
    rotWorld(map[size_t(HB::LeftUpperArm)], Quat::axisAngle({0, 1, 0}, -1.2f));
    rotWorld(map[size_t(HB::RightLowerArm)], Quat::axisAngle({1, 0, 0}, 1.4f));
    rotWorld(map[size_t(HB::Spine)], Quat::axisAngle({0, 0, 1}, 0.4f));
    // Crouch: hips down 25 cm, legs bent (feet stay put via IK in the game rig is not modelled;
    // instead we move the hips and check the avatar's feet reach the game's scaled foot targets).
    int pelvis = map[size_t(HB::Hips)];
    std::vector<Xform> pose = gameFK(rig, local);
    // Move whole body down by translating the pelvis in component space.
    Xform pelvisG = pose[size_t(pelvis)];
    Xform pelvisDown = {pelvisG.r, pelvisG.t - Vec3{0, 0, 25}};
    {
        int parent = rig.skel.parents[size_t(pelvis)];
        local[size_t(pelvis)] = pose[size_t(parent)].inverse() * pelvisDown;
    }
    pose = gameFK(rig, local);

    rt.solve(pose, AG);
    checkProportions(original, av, AG, rep.scale, "animated + foot IK");
    for (HB a : {HB::LeftUpperArm, HB::RightLowerArm, HB::Spine}) {
        HB c = a == HB::LeftUpperArm ? HB::LeftLowerArm : a == HB::RightLowerArm ? HB::RightHand : HB::Chest;
        Vec3 ad = normalize(A(AG, c) - A(AG, a));
        Vec3 gd = normalize(Gp(pose, c) - Gp(pose, a));
        if (verbose && dot(ad, gd) < 0.999f) std::printf("  dir mismatch %s: %.4f\n", humanBoneName(a), dot(ad, gd));
        CHECK(dot(ad, gd) > 0.999f);
    }
    CHECK_NEAR(boneLen(AG, HB::LeftUpperArm, HB::LeftLowerArm), upperArmLen, 1e-2);
    CHECK_NEAR(boneLen(AG, HB::LeftLowerLeg, HB::LeftFoot), shinLen, 1e-2);
    // Foot IK: game feet didn't move (only the pelvis dropped and legs follow rigidly in the
    // game rig, so the game's feet went down too). Avatar foot must track the game foot motion.
    Vec3 gFootDelta = Gp(pose, HB::LeftFoot) - Gp(restPose, HB::LeftFoot);
    Vec3 aFootRest = alignedLeftFoot;
    Vec3 expected = aFootRest + Vec3{gFootDelta.x, gFootDelta.y, 0} + up * (gFootDelta.z * rep.legRatio);
    CHECK_NEAR(length(A(AG, HB::LeftFoot) - expected), 0.0, 1.0);  // within 1 cm

    // Spring bones run and keep bone length.
    SpringBoneSim sim;
    sim.reset(av);
    std::vector<Xform> S = AG;
    for (int f = 0; f < 30; ++f) sim.update(av, S, Xform(Quat(), {f * 3.0f, 0, 0}), 1.0f / 60.0f);
    checkProportions(original, av, S, rep.scale, "spring bones");
    if (!av.springs.empty() && av.springs[0].joints.size()) {
        int hb = av.springs[0].joints[0].bone;
        CHECK(std::isfinite(S[size_t(hb)].r.w));
    }
}

static void testRetarget() {
    std::printf("retarget\n");
    for (int v : {1, 0}) {
        auto glb = makeVrm(v, 1.50f, 0.0f, 0.95f);
        Avatar av;
        std::string err;
        CHECK(loadVrmMemory(glb, av, err));
        fitAndCheck(av, v ? "synthetic VRM1" : "synthetic VRM0", true);
    }
}

static void testBoneMap() {
    std::printf("bone map\n");
    {
        std::vector<std::string> n = {"mixamorig:Hips", "mixamorig:Spine", "mixamorig:Spine1", "mixamorig:Spine2", "mixamorig:Neck", "mixamorig:Head",
                                      "mixamorig:LeftShoulder", "mixamorig:LeftArm", "mixamorig:LeftForeArm", "mixamorig:LeftHand",
                                      "mixamorig:LeftUpLeg", "mixamorig:LeftLeg", "mixamorig:LeftFoot", "mixamorig:LeftToeBase",
                                      "mixamorig:LeftHandThumb1", "mixamorig:LeftHandThumb2", "mixamorig:LeftHandThumb3"};
        std::vector<int> p = {-1, 0, 1, 2, 3, 4, 3, 6, 7, 8, 0, 10, 11, 12, 9, 14, 15};
        HumanMap m = autoMapBones(n, p);
        CHECK(m[size_t(HB::Hips)] == 0);
        CHECK(m[size_t(HB::Spine)] == 1 && m[size_t(HB::Chest)] == 2 && m[size_t(HB::UpperChest)] == 3);
        CHECK(m[size_t(HB::LeftUpperArm)] == 7 && m[size_t(HB::LeftLowerArm)] == 8);
        CHECK(m[size_t(HB::LeftUpperLeg)] == 10 && m[size_t(HB::LeftLowerLeg)] == 11 && m[size_t(HB::LeftToes)] == 13);
        CHECK(m[size_t(HB::LeftThumbMetacarpal)] == 14 && m[size_t(HB::LeftThumbDistal)] == 16);
        CHECK(m[size_t(HB::RightHand)] == -1);
    }
    {
        std::vector<std::string> n = {"root", "pelvis", "spine_01", "spine_02", "spine_03", "neck_01", "head",
                                      "clavicle_r", "upperarm_r", "lowerarm_r", "hand_r", "upperarm_twist_01_r",
                                      "thigh_r", "calf_r", "foot_r", "ball_r", "index_01_r", "index_02_r", "index_03_r"};
        std::vector<int> p = {-1, 0, 1, 2, 3, 4, 5, 4, 7, 8, 9, 8, 1, 12, 13, 14, 10, 16, 17};
        HumanMap m = autoMapBones(n, p);
        CHECK(m[size_t(HB::Hips)] == 1 && m[size_t(HB::Neck)] == 5 && m[size_t(HB::Head)] == 6);
        CHECK(m[size_t(HB::Spine)] == 2 && m[size_t(HB::UpperChest)] == 4);
        CHECK(m[size_t(HB::RightUpperArm)] == 8 && m[size_t(HB::RightLowerArm)] == 9 && m[size_t(HB::RightHand)] == 10);
        CHECK(m[size_t(HB::RightUpperLeg)] == 12 && m[size_t(HB::RightToes)] == 15);
        CHECK(m[size_t(HB::RightIndexProximal)] == 16 && m[size_t(HB::RightIndexDistal)] == 18);
        Json ov = Json::parse(R"({"rightToes":"","head":"neck_01"})");
        applyBoneOverrides(m, n, ov);
        CHECK(m[size_t(HB::RightToes)] == -1 && m[size_t(HB::Head)] == 5);
    }
    {
        BoneNameInfo i = analyseBoneName("Bip01 L UpperArm");
        CHECK(i.side == Side::Left && i.body == "upperarm");
        i = analyseBoneName("RForeArm");
        CHECK(i.side == Side::Right && i.body == "forearm");
        i = analyseBoneName("lThigh");
        CHECK(i.side == Side::Left && i.body == "thigh");
    }
}

static std::vector<float> synthVowel(float f1, float f2, float fs, int n, float f0 = 120.0f, float amp = 0.3f) {
    // Glottal pulse train through a cascade of 2-pole resonators (F1, F2, F3).
    std::vector<float> x(size_t(n), 0.0f);
    int period = int(fs / f0);
    for (int i = 0; i < n; i += period) x[size_t(i)] = 1.0f;
    for (float F : {f1, f2, 2600.0f}) {
        float bw = 90.0f;
        float r = std::exp(-3.14159265f * bw / fs);
        float th = 2 * 3.14159265f * F / fs;
        float a1 = 2 * r * std::cos(th), a2 = -r * r;
        float y1 = 0, y2 = 0;
        for (auto& v : x) {
            float y = v + a1 * y1 + a2 * y2;
            y2 = y1;
            y1 = y;
            v = y;
        }
    }
    float peak = 0;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    for (auto& v : x) v = v / peak * amp;
    return x;
}

static void testVisemes() {
    std::printf("visemes\n");
    struct V { int vis; float f1, f2; };
    const V vowels[] = {{VisAA, 760, 1250}, {VisIH, 300, 2250}, {VisOU, 330, 1000}, {VisEE, 500, 1850}, {VisOH, 520, 880}};
    for (auto& v : vowels) {
        auto x = synthVowel(v.f1, v.f2, 16000.0f, 512);
        float f1, f2;
        bool ok = VisemeAnalyzer::estimateFormants(x, 16000.0f, f1, f2);
        CHECK(ok);
        auto w = VisemeAnalyzer::classify(f1, f2);
        int best = 0;
        for (int k = 1; k < VisCount; ++k) if (w[size_t(k)] > w[size_t(best)]) best = k;
        std::printf("  %s: F1 %.0f F2 %.0f -> %s\n", visemeExpression(v.vis), f1, f2, visemeExpression(best));
        CHECK(best == v.vis);
    }
    // Streaming path at 48 kHz: a sustained "aa" opens the mouth, silence closes it.
    VisemeAnalyzer an(48000);
    auto aa = synthVowel(760, 1250, 48000.0f, 48000);
    an.push(aa.data(), aa.size());
    CHECK(an.current().voiced);
    CHECK(an.current().weights[VisAA] > 0.3f);
    std::vector<float> quiet(48000, 0.0f);
    an.push(quiet.data(), quiet.size());
    float total = 0;
    for (float w : an.current().weights) total += w;
    CHECK(total < 0.05f);
    // Broadband noise (music/SFX-like hiss) should not be classified as speech.
    VisemeAnalyzer an2(48000);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-0.3f, 0.3f);
    std::vector<float> noise(48000);
    for (auto& v : noise) v = u(rng);
    std::vector<float> hp(noise.size());
    for (size_t i = 1; i < noise.size(); ++i) hp[i] = noise[i] - noise[i - 1];  // emphasise highs
    an2.push(hp.data(), hp.size());
    CHECK(!an2.current().voiced);
}

static void testClothing() {
    std::printf("clothing\n");
    AvatarProfile p;
    p.clothing = {{"Jacket", {"Jacket_01"}}, {"Top", {"Tops_01_CLOTH"}}, {"Shoes", {"Shoes_01_CLOTH", "Socks"}}};
    ClothingState cs;
    cs.reset(p.clothing.size());
    std::mt19937 rng(42);
    std::vector<int> lost;
    for (int k = 0; k < 4; ++k) lost.push_back(cs.loseRandomItem(rng));
    CHECK(lost[3] == -1);
    CHECK(lost[0] != lost[1] && lost[1] != lost[2] && lost[0] != lost[2]);
    CHECK(cs.visibleCount() == 0);
    cs.reset(3);
    cs.setHidden(2, true);
    auto hm = cs.hiddenMaterials(p, {"Body", "Shoes_01_CLOTH", "Socks", "Tops_01_CLOTH"});
    CHECK(!hm[0] && hm[1] && hm[2] && !hm[3]);

    RoundTracker rt;
    using E = RoundTracker::Event;
    CHECK(rt.update(false, 0) == E::None);
    CHECK(rt.update(true, 0) == E::NewMatch);
    CHECK(rt.update(true, 0) == E::None);
    CHECK(rt.update(true, 1) == E::RoundLost);
    CHECK(rt.update(true, 1) == E::None);
    CHECK(rt.update(false, 1) == E::None);  // brief flicker / bar transition
    CHECK(rt.update(true, 2) == E::RoundLost);
    CHECK(rt.update(true, 0) == E::NewMatch);  // rematch

    // Suggested clothing from VRoid material names.
    Avatar av;
    for (const char* n : {"N00_000_00_Body_00_SKIN (Instance)", "N00_002_01_Tops_01_CLOTH (Instance)", "N00_001_01_Bottoms_01_CLOTH (Instance)",
                          "N00_000_00_Shoes_01_CLOTH (Instance)", "N00_000_00_HairBack_00_HAIR (Instance)", "N00_010_01_Onepiece_00_CLOTH (Instance)"}) {
        Material m;
        m.name = n;
        av.materials.push_back(m);
    }
    AvatarProfile q;
    q.suggestClothing(av);
    CHECK(q.clothing.size() == 3);
    if (q.clothing.size() == 3) {
        CHECK(q.clothing[0].name == "Top" && q.clothing[0].materials.size() == 2);
        CHECK(q.clothing[1].name == "Bottoms" && q.clothing[2].name == "Shoes");
    }
    // Profile JSON roundtrip.
    q.syncWithAvatar(av);
    q.materials.begin()->second.baseColor[0] = 0.25f;
    q.scale = 1.1f;
    AvatarProfile r = AvatarProfile::fromJson(Json::parse(q.toJson().dump()));
    CHECK_NEAR(r.scale, 1.1, 1e-4);
    CHECK_NEAR(r.materials.begin()->second.baseColor[0], 0.25, 1e-4);
    CHECK(r.clothing.size() == 3);
    CHECK(profilePathFor("C:\\x\\avatars\\Miku.vrm") == "C:\\x\\avatars\\Miku.profile.json");
}

static void testSteam() {
    std::printf("steam\n");
    std::string vdf = R"("libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"apps" { "228980" "1" }
	}
	"1"
	{
		"path"		"D:\\SteamLibrary"
		"apps" { "627270" "123" }
	}
})";
    auto libs = parseLibraryFolders(vdf);
    CHECK(libs.size() == 2);
    if (libs.size() == 2) CHECK(libs[1] == "D:\\SteamLibrary");
    std::string old = "\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\t\"1234\"\n\t\"1\"\t\t\"E:\\\\Games\\\\Steam\"\n}\n";
    libs = parseLibraryFolders(old);
    CHECK(libs.size() == 1 && libs[0] == "E:\\Games\\Steam");
    CHECK(parseAcfInstallDir("\"AppState\"\n{\n\"appid\" \"627270\"\n\"installdir\"\t\"Injustice2\"\n}") == "Injustice2");
}

static void testSamples() {
    const char* env = std::getenv("I2V_SAMPLE_VRMS");
    if (!env || !*env) return;
    std::printf("sample VRMs\n");
    std::string s = env;
    size_t p = 0;
    while (p < s.size()) {
        size_t q = s.find(';', p);
        std::string path = s.substr(p, q == std::string::npos ? std::string::npos : q - p);
        p = q == std::string::npos ? s.size() : q + 1;
        Avatar av;
        std::string err;
        bool ok = loadVrmFile(path, av, err);
        std::printf("  %s: %s (%zu verts, %zu morphs, %zu springs)\n", path.c_str(), ok ? "ok" : err.c_str(), av.vertices.size(), av.morphs.size(), av.springs.size());
        CHECK(ok);
        if (ok) fitAndCheck(av, path.c_str(), true);
    }
}


// ------------------------------------------------------------ layout probes
// Fake process memory: a few blocks at fixed addresses.
struct FakeMem {
    std::deque<std::pair<uint64_t, std::vector<uint8_t>>> blocks;  // deque: add() keeps references valid
    std::vector<uint8_t>& add(uint64_t at, size_t size) {
        blocks.push_back({at, std::vector<uint8_t>(size, 0)});
        return blocks.back().second;
    }
    MemReader reader() const {
        return [this](uint64_t a, void* out, size_t n) {
            for (auto& b : blocks)
                if (a >= b.first && a + n <= b.first + b.second.size()) {
                    std::memcpy(out, b.second.data() + (a - b.first), n);
                    return true;
                }
            return false;
        };
    }
};
template <class T> static void put(std::vector<uint8_t>& b, size_t at, const T& v) { std::memcpy(b.data() + at, &v, sizeof(T)); }

static void testLayoutProbe() {
    std::printf("layout probes\n");
    GameSkeleton ref = makeReferenceSkeleton(180.0f);
    size_t n = ref.names.size();
    // Bone-aligned frames, like real game rigs: each bone's X axis points at its first child.
    std::vector<Xform> G(n), L(n);
    for (size_t i = 0; i < n; ++i) {
        int child = -1;
        for (size_t c = 0; c < n; ++c) if (ref.parents[c] == int(i)) { child = int(c); break; }
        Vec3 dir = child >= 0 ? ref.restGlobal[size_t(child)].t - ref.restGlobal[i].t : Vec3{1, 0, 0};
        if (length(dir) < 1e-3f) dir = {0, 0, 1};
        G[i] = Xform(fromTo({1, 0, 0}, normalize(dir)), ref.restGlobal[i].t);
    }
    for (size_t i = 0; i < n; ++i) {
        int p = ref.parents[i];
        L[i] = p >= 0 ? G[size_t(p)].inverse() * G[i] : G[i];
    }
    std::vector<std::string> boneNames = ref.names;
    NameResolver names = [&](int32_t idx, int32_t num) -> std::string {
        if (num != 0 || idx < 100 || idx >= 100 + int(n)) return "";
        return boneNames[size_t(idx - 100)];
    };

    for (int conjStored = 0; conjStored < 2; ++conjStored) {
        FakeMem mem;
        const uint64_t kObj = 0x100000, kData = 0x200000, kDecoy = 0x300000;
        auto& obj = mem.add(kObj, 0x800);
        auto& decoy = mem.add(kDecoy, n * 68);
        for (size_t k = 0; k < decoy.size() / 4; ++k) put(decoy, k * 4, float(k) * 0.37f);
        put(obj, 0x100, kDecoy); put(obj, 0x108, int32_t(n)); put(obj, 0x10C, int32_t(n));
        put(obj, 0x2A0, kData); put(obj, 0x2A8, int32_t(n)); put(obj, 0x2AC, int32_t(n + 4));
        // Inverse bind matrices (row-vector FMatrix), as UE3 keeps in USkeletalMesh::RefBasesInvMatrix.
        const uint64_t kBind = 0x400000;
        auto& bindMem = mem.add(kBind, n * 64);
        put(obj, 0x3A0, kBind); put(obj, 0x3A8, int32_t(n)); put(obj, 0x3AC, int32_t(n));
        for (size_t i = 0; i < n; ++i) {
            Mat4 inv = G[i].toMat4().inverse();
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) put(bindMem, i * 64 + size_t(r * 4 + c) * 4, inv.m[c][r]);
        }
        // UE3 FMeshBone: Name(8) Flags(4) Orientation(16) Position(12) Length+Sizes(16) NumChildren(4) Parent(4) Color(4)
        auto& recs = mem.add(kData, n * 68);
        for (size_t i = 0; i < n; ++i) {
            size_t b = i * 68;
            put(recs, b + 0, int32_t(100 + i)); put(recs, b + 4, int32_t(0));
            Quat q = conjStored && i > 0 ? L[i].r.conjugate() : L[i].r;
            put(recs, b + 12, q.x); put(recs, b + 16, q.y); put(recs, b + 20, q.z); put(recs, b + 24, q.w);
            put(recs, b + 28, L[i].t.x); put(recs, b + 32, L[i].t.y); put(recs, b + 36, L[i].t.z);
            put(recs, b + 40, length(L[i].t));
            int kids = 0;
            for (size_t c = 0; c < n; ++c) kids += ref.parents[c] == int(i);
            put(recs, b + 56, int32_t(kids));
            put(recs, b + 60, int32_t(i == 0 ? 0 : ref.parents[i]));
            put(recs, b + 64, uint32_t(0xFF8040FFu));
        }
        RefSkeletonLayout lay;
        std::string log;
        bool ok = probeRefSkeleton(mem.reader(), {0, kObj}, 0x800, int(n), names, lay, log);
        CHECK(ok);
        CHECK(lay.arrayField == 0x2A0);
        CHECK(lay.stride == 68);
        CHECK(lay.name == 0);
        CHECK(lay.rotation == 12);
        CHECK(lay.position == 28);
        CHECK(lay.parent == 60);
        GameSkeleton sk;
        std::vector<Xform> restLocal;
        std::string err;
        CHECK(readRefSkeleton(mem.reader(), lay, names, sk, restLocal, err));
        CHECK(sk.names == ref.names);
        CHECK(sk.parents == ref.parents);
        // This rig is ambiguous for the head/feet heuristic, which then keeps the UE3 default.
        CHECK(!detectConjugateNonRoot(sk.parents, restLocal, sk.names, {0, 0, 1}));
        std::vector<Xform> bind;
        CHECK(probeBindPose(mem.reader(), {kObj}, 0x800, int(n), bind, log));
        bool conj = !conjStored;
        CHECK(conjugateFromBindPose(sk.parents, restLocal, bind, conj));
        CHECK(conj == bool(conjStored));
        buildRestGlobals(sk.parents, restLocal, conj, sk.restGlobal);
        float maxErr = 0;
        for (size_t i = 0; i < n; ++i) maxErr = std::max(maxErr, length(sk.restGlobal[i].t - ref.restGlobal[i].t));
        CHECK_NEAR(maxErr, 0.0, 1e-3);

        // Animated local atoms (stored in the same convention as the RefSkeleton).
        std::vector<Xform> animLocal = L;
        auto bend = [&](const char* nm, Vec3 axis, float a) {
            for (size_t i = 0; i < n; ++i) if (ref.names[i] == nm) animLocal[i].r = (animLocal[i].r * Quat::axisAngle(axis, a)).normalized();
        };
        bend("Spine", {0, 0, 1}, 0.4f);
        bend("LeftUpperArm", {0, 1, 0}, 0.9f);
        bend("RightLowerLeg", {0, 1, 0}, -0.7f);
        std::vector<Xform> expected = animLocal;
        localToComponent(ref.parents, false, expected);
        std::vector<Xform> atoms = animLocal;
        if (conjStored) for (size_t i = 1; i < n; ++i) atoms[i].r = atoms[i].r.conjugate();
        CHECK(atomsLookLocal(atoms, restLocal, sk));
        bool atomConj = conj != atomsConjugatedVsRef(atoms, restLocal);
        CHECK(atomConj == bool(conjStored));
        localToComponent(sk.parents, atomConj, atoms);
        float poseErr = 0;
        for (size_t i = 0; i < n; ++i) poseErr = std::max(poseErr, length(atoms[i].t - expected[i].t));
        CHECK_NEAR(poseErr, 0.0, 1e-3);
        // Component-space atoms are recognised as such.
        CHECK(!atomsLookLocal(expected, restLocal, sk));
        // Undoing a hide-by-scale.
        std::vector<Xform> tiny = expected;
        scalePose(tiny, 0.01f);
        float ratio = poseScaleRatio(tiny, sk);
        CHECK_NEAR(ratio, 0.01, 1e-4);
        scalePose(tiny, 1.0f / ratio);
        CHECK_NEAR(length(tiny[6].t - expected[6].t), 0.0, 1e-2);
    }

    // Local-to-world matrix search.
    {
        FakeMem mem;
        auto& obj = mem.add(0x500000, 0x400);
        float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        put(obj, 0x80, ident);                       // identity at the origin: skipped
        float skew[16] = {2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 5, 5, 1};
        put(obj, 0x100, skew);                       // non-uniform scale: skipped
        float l2w[16] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 100, -250, 0, 1};
        put(obj, 0x1C0, l2w);
        int64_t field = -1;
        CHECK(probeLocalToWorld(mem.reader(), 0x500000, 0x400, field));
        CHECK(field == 0x1C0);
    }
    uint8_t disp[4] = {0x28, 0x03, 0x00, 0x00};
    CHECK(readDisplacement(disp, 4) == 0x328);
    uint8_t neg[1] = {0xF0};
    CHECK(readDisplacement(neg, 1) == -16);
}

int main() {
    testJson();
    testVrmLoad(1);
    testVrmLoad(0);
    testRetarget();
    testBoneMap();
    testVisemes();
    testClothing();
    testSteam();
    testLayoutProbe();
    testSamples();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
