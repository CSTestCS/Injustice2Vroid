#include "Retarget.h"

#include <cmath>

namespace i2v {

namespace {

// Next bone along the chain, used to measure a bone's direction.
std::vector<HB> directionChildren(HB b) {
    switch (b) {
        case HB::Hips: return {HB::Spine};
        case HB::Spine: return {HB::Chest, HB::UpperChest, HB::Neck};
        case HB::Chest: return {HB::UpperChest, HB::Neck};
        case HB::UpperChest: return {HB::Neck};
        case HB::Neck: return {HB::Head};
        case HB::LeftShoulder: return {HB::LeftUpperArm};
        case HB::RightShoulder: return {HB::RightUpperArm};
        case HB::LeftUpperArm: return {HB::LeftLowerArm};
        case HB::RightUpperArm: return {HB::RightLowerArm};
        case HB::LeftLowerArm: return {HB::LeftHand};
        case HB::RightLowerArm: return {HB::RightHand};
        case HB::LeftHand: return {HB::LeftMiddleProximal, HB::LeftIndexProximal};
        case HB::RightHand: return {HB::RightMiddleProximal, HB::RightIndexProximal};
        case HB::LeftUpperLeg: return {HB::LeftLowerLeg};
        case HB::RightUpperLeg: return {HB::RightLowerLeg};
        case HB::LeftLowerLeg: return {HB::LeftFoot};
        case HB::RightLowerLeg: return {HB::RightFoot};
        case HB::LeftFoot: return {HB::LeftToes};
        case HB::RightFoot: return {HB::RightToes};
        default: break;
    }
    int k = int(b);
    if (k >= int(HB::LeftThumbMetacarpal)) {
        int base = k >= int(HB::RightThumbMetacarpal) ? int(HB::RightThumbMetacarpal) : int(HB::LeftThumbMetacarpal);
        if ((k - base) % 3 != 2) return {HB(k + 1)};
    }
    return {};
}

Mat4 frameMatrix(const Vec3& side, const Vec3& up, const Vec3& fwd) {
    Mat4 m;
    m.m[0][0] = side.x; m.m[1][0] = side.y; m.m[2][0] = side.z;
    m.m[0][1] = up.x;   m.m[1][1] = up.y;   m.m[2][1] = up.z;
    m.m[0][2] = fwd.x;  m.m[1][2] = fwd.y;  m.m[2][2] = fwd.z;
    return m;
}

// Orthonormal body frame from hip joints (side) and hips->head (up).
Mat4 bodyFrame(const Vec3& leftLeg, const Vec3& rightLeg, const Vec3& hips, const Vec3& head) {
    Vec3 up = normalize(head - hips);
    Vec3 side = rightLeg - leftLeg;
    side = normalize(side - up * dot(side, up));
    Vec3 fwd = cross(up, side);
    return frameMatrix(side, up, fwd);
}

}  // namespace

float skeletonHeight(const Vec3& head, const Vec3& la, const Vec3& ra, const Vec3& up) {
    float ankle = 0.5f * (dot(la, up) + dot(ra, up));
    return dot(head, up) - ankle;
}

bool Retargeter::setup(Avatar& av, const GameSkeleton& game, const HumanMap& map, const RetargetOptions& opt,
                       FitReport& rep, std::string& error) {
    av_ = &av;
    game_ = game;
    map_ = map;
    opt_ = opt;
    opt_.up = normalize(opt_.up);
    const Vec3 up = opt_.up;

    auto gpos = [&](HB b) { return game_.restGlobal[size_t(map_[size_t(b)])].t; };
    auto apos = [&](HB b) { return av.bones[size_t(av.humanBone(b))].restGlobal.t; };
    auto both = [&](HB b) { return map_[size_t(b)] >= 0 && size_t(map_[size_t(b)]) < game_.restGlobal.size() && av.humanBone(b) >= 0; };

    for (HB req : {HB::Hips, HB::Head, HB::LeftUpperLeg, HB::RightUpperLeg, HB::LeftFoot, HB::RightFoot}) {
        if (!both(req)) {
            error = std::string("cannot fit avatar: humanoid bone '") + humanBoneName(req) +
                    "' is not mapped to a game bone (see the Bone Map tab / bonemap.json)";
            return false;
        }
    }

    // 1) Uniform scale so the avatar's head-to-ankle height matches the character's.
    rep.gameHeight = skeletonHeight(gpos(HB::Head), gpos(HB::LeftFoot), gpos(HB::RightFoot), up);
    rep.avatarHeight = skeletonHeight(apos(HB::Head), apos(HB::LeftFoot), apos(HB::RightFoot), up);
    if (rep.gameHeight <= 1e-4f || rep.avatarHeight <= 1e-4f) {
        error = "cannot fit avatar: degenerate skeleton height (check the 'basis' setting)";
        return false;
    }
    rep.scale = rep.gameHeight / rep.avatarHeight * (opt_.userScale > 0 ? opt_.userScale : 1.0f);
    av.scaleUniform(rep.scale);

    // 2) Facing: rotate the whole avatar so its body frame matches the game's.
    Mat4 Fa = bodyFrame(apos(HB::LeftUpperLeg), apos(HB::RightUpperLeg), apos(HB::Hips), apos(HB::Head));
    Mat4 Fg = bodyFrame(gpos(HB::LeftUpperLeg), gpos(HB::RightUpperLeg), gpos(HB::Hips), gpos(HB::Head));
    Quat face = quatFromMatrix(Fg * Fa.transposed());
    av.transformRigid(Xform(face, {}));

    // 4) Per-bone alignment rotations.
    size_t nb = av.bones.size();
    avatarHuman_.assign(nb, -1);
    align_.assign(nb, Quat());
    worldRot_.assign(nb, Quat());
    hasWorldRot_.assign(nb, 0);
    children_.assign(nb, {});
    for (size_t b = 0; b < nb; ++b)
        if (av.bones[b].parent >= 0) children_[size_t(av.bones[b].parent)].push_back(int(b));

    std::array<Quat, kHumanBoneCount> hAlign;
    std::array<bool, kHumanBoneCount> hHas{};
    rep.mappedBones = 0;
    for (int h = 0; h < kHumanBoneCount; ++h) {
        HB hb = HB(h);
        if (!both(hb) || hb == HB::LeftEye || hb == HB::RightEye || hb == HB::Jaw) continue;
        ++rep.mappedBones;
        for (HB c : directionChildren(hb)) {
            if (!both(c)) continue;
            Vec3 ad = apos(c) - apos(hb), gd = gpos(c) - gpos(hb);
            if (length(ad) < 1e-5f || length(gd) < 1e-5f) continue;
            hAlign[size_t(h)] = fromTo(ad, gd);
            hHas[size_t(h)] = true;
            break;
        }
    }
    for (int h = 0; h < kHumanBoneCount; ++h) {
        HB hb = HB(h);
        if (!both(hb) || hb == HB::LeftEye || hb == HB::RightEye || hb == HB::Jaw) continue;
        // Inherit alignment from the nearest humanoid ancestor that has one.
        HB p = hb;
        Quat a;
        for (int guard = 0; guard < 8; ++guard) {
            if (hHas[size_t(p)]) { a = hAlign[size_t(p)]; break; }
            if (p == HB::Hips) break;
            p = humanBoneParent(p);
        }
        int ab = av.humanBone(hb);
        avatarHuman_[size_t(ab)] = h;
        align_[size_t(ab)] = a;
    }
    gameHips_ = map_[size_t(HB::Hips)];
    avHips_ = av.humanBone(HB::Hips);

    // 3) Placement and height correction, measured on the *aligned* pose (the
    //    avatar posed like the game's reference pose), since straightening
    //    splayed legs or arms changes the overall height.
    const float ga = 0.5f * (dot(gpos(HB::LeftFoot), up) + dot(gpos(HB::RightFoot), up));
    auto alignedPose = [&](std::vector<Xform>& G) {
        bool ik = opt_.footIK;
        opt_.footIK = false;
        legRatio_ = 1.0f;
        solve(game_.restGlobal, G);
        opt_.footIK = ik;
    };
    auto place = [&] {
        std::vector<Xform> G;
        alignedPose(G);
        auto P = [&](HB b) { return G[size_t(av.humanBone(b))].t; };
        Vec3 dh = gpos(HB::Hips) - P(HB::Hips);
        dh = dh - up * dot(dh, up);
        float aa = 0.5f * (dot(P(HB::LeftFoot), up) + dot(P(HB::RightFoot), up));
        av.transformRigid(Xform(Quat(), dh + up * (ga - aa)));
    };
    for (int pass = 0; pass < 2; ++pass) {
        place();
        std::vector<Xform> G;
        alignedPose(G);
        auto P = [&](HB b) { return G[size_t(av.humanBone(b))].t; };
        float h = skeletonHeight(P(HB::Head), P(HB::LeftFoot), P(HB::RightFoot), up);
        float c = h > 1e-4f ? rep.gameHeight * (opt_.userScale > 0 ? opt_.userScale : 1.0f) / h : 1.0f;
        if (std::fabs(c - 1.0f) < 1e-4f) break;
        av.scaleUniform(c);
        rep.scale *= c;
    }
    place();

    std::vector<Xform> G;
    alignedPose(G);
    auto P = [&](HB b) { return G[size_t(av.humanBone(b))].t; };
    alignedFoot_[0] = P(HB::LeftFoot);
    alignedFoot_[1] = P(HB::RightFoot);
    float gLeg = dot(gpos(HB::Hips), up) - ga;
    float aLeg = dot(P(HB::Hips), up) - ga;
    legRatio_ = gLeg > 1e-4f ? aLeg / gLeg : 1.0f;
    rep.legRatio = legRatio_;
    return true;
}

void Retargeter::propagate(std::vector<Xform>& G, int from) const {
    // Mapped bones keep their target world rotation; others follow their rest local transform.
    if (hasWorldRot_[size_t(from)]) G[size_t(from)].r = worldRot_[size_t(from)];
    std::vector<int> stack(children_[size_t(from)].begin(), children_[size_t(from)].end());
    while (!stack.empty()) {
        int b = stack.back();
        stack.pop_back();
        const Bone& bone = av_->bones[size_t(b)];
        const Xform& parent = G[size_t(bone.parent)];
        Quat rot = hasWorldRot_[size_t(b)] ? worldRot_[size_t(b)] : (parent.r * bone.restLocal.r).normalized();
        G[size_t(b)] = {rot, parent.apply(bone.restLocal.t)};
        for (int c : children_[size_t(b)]) stack.push_back(c);
    }
}

void Retargeter::solveLegIK(std::vector<Xform>& G, HB upper, HB lower, HB foot, const Vec3& target) {
    int a = av_->humanBone(upper), b = av_->humanBone(lower), c = av_->humanBone(foot);
    if (a < 0 || b < 0 || c < 0 || !hasWorldRot_[size_t(a)] || !hasWorldRot_[size_t(b)]) return;
    Vec3 pa = G[size_t(a)].t, pb = G[size_t(b)].t, pc = G[size_t(c)].t;
    float l1 = length(pb - pa), l2 = length(pc - pb);
    if (l1 < 1e-5f || l2 < 1e-5f) return;
    float d = std::min(std::max(length(target - pa), std::fabs(l1 - l2) + 1e-3f), l1 + l2 - 1e-3f);

    Vec3 u = pb - pa, v = pc - pb;
    Vec3 n = cross(u, v);
    if (length(n) < 1e-6f * l1 * l2) {
        // Leg is straight: bend around the avatar's side axis (knee forward).
        Vec3 side = G[size_t(avHips_)].r.rotate({1, 0, 0});
        n = side;
    }
    n = normalize(n);
    float cur = std::acos(std::min(1.0f, std::max(-1.0f, dot(normalize(pa - pb), normalize(pc - pb)))));
    float des = std::acos(std::min(1.0f, std::max(-1.0f, (l1 * l1 + l2 * l2 - d * d) / (2 * l1 * l2))));
    Quat q1 = Quat::axisAngle(n, cur - des);
    Vec3 pc2 = pb + q1.rotate(pc - pb);
    Quat q2 = fromTo(pc2 - pa, target - pa);

    worldRot_[size_t(a)] = (q2 * worldRot_[size_t(a)]).normalized();
    worldRot_[size_t(b)] = (q2 * q1 * worldRot_[size_t(b)]).normalized();
    propagate(G, a);
}

void Retargeter::solve(const std::vector<Xform>& pose, std::vector<Xform>& G) {
    const Avatar& av = *av_;
    size_t nb = av.bones.size();
    G.resize(nb);
    const Vec3 up = opt_.up;

    for (size_t b = 0; b < nb; ++b) {
        int h = avatarHuman_[b];
        hasWorldRot_[b] = 0;
        if (h < 0) continue;
        int g = map_[size_t(h)];
        if (g < 0 || size_t(g) >= pose.size()) continue;
        Quat delta = pose[size_t(g)].r * game_.restGlobal[size_t(g)].r.conjugate();
        worldRot_[b] = (delta * align_[b] * av.bones[b].restGlobal.r).normalized();
        hasWorldRot_[b] = 1;
    }

    // Hips position: horizontal motion copied 1:1, vertical scaled by leg ratio.
    Vec3 hipsPos = av.bones[size_t(avHips_)].restGlobal.t;
    if (gameHips_ >= 0 && size_t(gameHips_) < pose.size()) {
        Vec3 d = pose[size_t(gameHips_)].t - game_.restGlobal[size_t(gameHips_)].t;
        float dv = dot(d, up);
        hipsPos = hipsPos + (d - up * dv) + up * (dv * legRatio_);
    }

    for (int b : av.boneOrder) {
        const Bone& bone = av.bones[size_t(b)];
        Xform parent = bone.parent >= 0 ? G[size_t(bone.parent)] : Xform();
        Vec3 pos = b == avHips_ ? hipsPos : (bone.parent >= 0 ? parent.apply(bone.restLocal.t) : bone.restLocal.t);
        Quat rot = hasWorldRot_[size_t(b)] ? worldRot_[size_t(b)] : (bone.parent >= 0 ? (parent.r * bone.restLocal.r).normalized() : bone.restLocal.r);
        G[size_t(b)] = {rot, pos};
    }

    if (opt_.footIK) {
        struct Leg { HB upper, lower, foot; };
        const Leg legs[2] = {{HB::LeftUpperLeg, HB::LeftLowerLeg, HB::LeftFoot}, {HB::RightUpperLeg, HB::RightLowerLeg, HB::RightFoot}};
        for (int side = 0; side < 2; ++side) {
            const Leg& leg = legs[side];
            int gf = map_[size_t(leg.foot)];
            if (gf < 0 || size_t(gf) >= pose.size()) continue;
            Vec3 d = pose[size_t(gf)].t - game_.restGlobal[size_t(gf)].t;
            float dv = dot(d, up);
            Vec3 target = alignedFoot_[side] + (d - up * dv) + up * (dv * legRatio_);
            solveLegIK(G, leg.upper, leg.lower, leg.foot, target);
        }
    }
    applyNodeConstraints(av, G);
}

// ------------------------------------------------------------------ springs

void SpringBoneSim::reset(const Avatar& av) {
    state_.assign(av.springs.size(), {});
    for (size_t c = 0; c < av.springs.size(); ++c) state_[c].assign(av.springs[c].joints.size(), State{});
    haveRoot_ = false;
}

void SpringBoneSim::update(const Avatar& av, std::vector<Xform>& G, const Xform& toWorld, float dt) {
    if (!enabled || av.springs.empty()) return;
    if (state_.size() != av.springs.size()) reset(av);
    dt = std::min(std::max(dt, 1.0f / 240.0f), 1.0f / 20.0f);

    // Large jumps (round reset, camera cut teleport) restart the simulation.
    Vec3 root = toWorld.t;
    float height = length(av.boundsMax - av.boundsMin);
    if (haveRoot_ && length(root - lastRoot_) > height * 0.5f)
        for (auto& ch : state_) for (auto& s : ch) s.init = false;
    lastRoot_ = root;
    haveRoot_ = true;

    size_t nb = av.bones.size();
    std::vector<Xform> W(nb);
    for (size_t b = 0; b < nb; ++b) W[b] = toWorld * G[b];
    std::vector<char> touched(nb, 0);

    for (size_t c = 0; c < av.springs.size(); ++c) {
        const SpringChain& chain = av.springs[c];
        for (size_t j = 0; j < chain.joints.size(); ++j) {
            const SpringJoint& sj = chain.joints[j];
            const Bone& bone = av.bones[size_t(sj.bone)];
            State& st = state_[c][j];
            Xform parentW = bone.parent >= 0 ? W[size_t(bone.parent)] : toWorld;
            Vec3 head = parentW.apply(bone.restLocal.t);
            Quat restRot = (parentW.r * bone.restLocal.r).normalized();
            float len = length(sj.tailLocal);
            if (len < 1e-6f) continue;
            Vec3 axis = sj.tailLocal * (1.0f / len);
            if (!st.init) {
                st.cur = st.prev = head + restRot.rotate(sj.tailLocal);
                st.init = true;
            }
            Vec3 next = st.cur + (st.cur - st.prev) * (1.0f - sj.drag) + restRot.rotate(axis) * (sj.stiffness * dt) +
                        sj.gravityDir * (sj.gravityPower * dt);
            next = head + normalize(next - head) * len;
            for (int ci : chain.colliders) {
                if (ci < 0 || size_t(ci) >= av.colliders.size()) continue;
                const SpringCollider& col = av.colliders[size_t(ci)];
                if (col.bone < 0 || size_t(col.bone) >= nb) continue;
                Xform cw = W[size_t(col.bone)];
                Vec3 p0 = cw.apply(col.offset), p1 = cw.apply(col.tail);
                Vec3 seg = p1 - p0;
                float t = col.capsule && dot(seg, seg) > 1e-12f ? std::min(1.0f, std::max(0.0f, dot(next - p0, seg) / dot(seg, seg))) : 0.0f;
                Vec3 cp = p0 + seg * t;
                float r = col.radius + sj.hitRadius;
                Vec3 diff = next - cp;
                float dist = length(diff);
                if (dist < r && dist > 1e-6f) {
                    next = cp + diff * (r / dist);
                    next = head + normalize(next - head) * len;
                }
            }
            st.prev = st.cur;
            st.cur = next;
            Quat rot = (fromTo(restRot.rotate(axis), next - head) * restRot).normalized();
            W[size_t(sj.bone)] = {rot, head};
            touched[size_t(sj.bone)] = 1;
        }
    }
    // Non-spring descendants of simulated bones follow their parents.
    Xform inv = toWorld.inverse();
    for (int b : av.boneOrder) {
        const Bone& bone = av.bones[size_t(b)];
        if (touched[size_t(b)]) { G[size_t(b)] = inv * W[size_t(b)]; continue; }
        if (bone.parent >= 0 && touched[size_t(bone.parent)]) {
            W[size_t(b)] = W[size_t(bone.parent)] * bone.restLocal;
            G[size_t(b)] = inv * W[size_t(b)];
            touched[size_t(b)] = 1;
        }
    }
}

}  // namespace i2v
