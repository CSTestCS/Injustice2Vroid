#include "ReferenceSkeleton.h"

#include <cmath>
#include <string>

namespace i2v {

namespace {

struct RJ { const char* name; int parent; float x, y, z; };  // x right, y forward, z up (cm, 180cm tall)

const RJ kJoints[] = {
    {"Root", -1, 0, 0, 0},
    {"Hips", 0, 0, 0, 98},
    {"Spine", 1, 0, 0, 108},
    {"Chest", 2, 0, 0, 124},
    {"UpperChest", 3, 0, 0, 138},
    {"Neck", 4, 0, 0, 152},
    {"Head", 5, 0, 0, 160},
    {"LeftShoulder", 4, -4, 0, 146},
    {"LeftUpperArm", 7, -17, 0, 146},
    {"LeftLowerArm", 8, -35, 0, 126},
    {"LeftHand", 9, -52, 0, 106},
    {"LeftMiddleProximal", 10, -57, 0, 99},
    {"RightShoulder", 4, 4, 0, 146},
    {"RightUpperArm", 12, 17, 0, 146},
    {"RightLowerArm", 13, 35, 0, 126},
    {"RightHand", 14, 52, 0, 106},
    {"RightMiddleProximal", 15, 57, 0, 99},
    {"LeftUpperLeg", 1, -10, 0, 94},
    {"LeftLowerLeg", 17, -10, 0, 51},
    {"LeftFoot", 18, -10, 0, 9},
    {"LeftToes", 19, -10, 13, 2},
    {"RightUpperLeg", 1, 10, 0, 94},
    {"RightLowerLeg", 21, 10, 0, 51},
    {"RightFoot", 22, 10, 0, 9},
    {"RightToes", 23, 10, 13, 2},
};

int find(const GameSkeleton& s, const char* n) {
    for (size_t i = 0; i < s.names.size(); ++i) if (s.names[i] == n) return int(i);
    return -1;
}

}  // namespace

GameSkeleton makeReferenceSkeleton(float heightCm) {
    GameSkeleton s;
    float k = heightCm / 180.0f;
    for (const RJ& j : kJoints) {
        s.names.push_back(j.name);
        s.parents.push_back(j.parent);
        // Unreal: X forward, Y right, Z up. Character faces +X.
        s.restGlobal.push_back(Xform(Quat(), Vec3{j.y * k, j.x * k, j.z * k}));
    }
    return s;
}

std::vector<Xform> referenceIdlePose(const GameSkeleton& ref, float t, float talk) {
    size_t n = ref.restGlobal.size();
    std::vector<Xform> local(n), G(n);
    for (size_t i = 0; i < n; ++i) {
        int p = ref.parents[i];
        local[i] = p >= 0 ? ref.restGlobal[size_t(p)].inverse() * ref.restGlobal[i] : ref.restGlobal[i];
    }
    auto rot = [&](const char* name, const Vec3& axis, float ang) {
        int b = find(ref, name);
        if (b >= 0) local[size_t(b)].r = (Quat::axisAngle(axis, ang) * local[size_t(b)].r).normalized();
    };
    float breathe = std::sin(t * 1.7f);
    float sway = std::sin(t * 0.6f);
    rot("Spine", {0, 1, 0}, 0.02f * breathe);
    rot("Chest", {0, 1, 0}, 0.015f * breathe);
    rot("Hips", {0, 0, 1}, 0.05f * sway);
    rot("Head", {0, 1, 0}, 0.04f * std::sin(t * 0.9f) + 0.05f * talk * std::sin(t * 9.0f));
    // Relaxed stance: elbows slightly bent, arms a little forward.
    rot("LeftUpperArm", {1, 0, 0}, 0.25f);
    rot("RightUpperArm", {1, 0, 0}, -0.25f);
    rot("LeftLowerArm", {0, 1, 0}, -0.35f - 0.05f * breathe);
    rot("RightLowerArm", {0, 1, 0}, -0.35f - 0.05f * breathe);
    for (size_t i = 0; i < n; ++i) {
        int p = ref.parents[i];
        G[i] = p >= 0 ? G[size_t(p)] * local[i] : local[i];
    }
    // Slight bob.
    int hips = find(ref, "Hips");
    if (hips >= 0) {
        Vec3 bob{0, 0, -0.6f * (1 + breathe)};
        std::vector<int> stack{hips};
        while (!stack.empty()) {
            int b = stack.back();
            stack.pop_back();
            G[size_t(b)].t += bob;
            if (ref.names[size_t(b)].find("Foot") != std::string::npos) continue;
            for (size_t c = 0; c < n; ++c) if (ref.parents[c] == b) stack.push_back(int(c));
        }
    }
    return G;
}

}  // namespace i2v
