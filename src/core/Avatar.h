// In-memory representation of a VRM avatar (VRM 0.x and VRM 1.0), loaded
// straight from the .vrm (glTF binary) file the player picked. All geometry is
// baked into the avatar's rest pose ("model space"), so a skinning matrix is
// simply  animatedGlobal * inverse(restGlobal).
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Math.h"

namespace i2v {

// VRM 1.0 humanoid bone names (VRM 0.x names are translated on load).
enum class HB : int {
    Hips, Spine, Chest, UpperChest, Neck, Head, LeftEye, RightEye, Jaw,
    LeftUpperLeg, LeftLowerLeg, LeftFoot, LeftToes,
    RightUpperLeg, RightLowerLeg, RightFoot, RightToes,
    LeftShoulder, LeftUpperArm, LeftLowerArm, LeftHand,
    RightShoulder, RightUpperArm, RightLowerArm, RightHand,
    LeftThumbMetacarpal, LeftThumbProximal, LeftThumbDistal,
    LeftIndexProximal, LeftIndexIntermediate, LeftIndexDistal,
    LeftMiddleProximal, LeftMiddleIntermediate, LeftMiddleDistal,
    LeftRingProximal, LeftRingIntermediate, LeftRingDistal,
    LeftLittleProximal, LeftLittleIntermediate, LeftLittleDistal,
    RightThumbMetacarpal, RightThumbProximal, RightThumbDistal,
    RightIndexProximal, RightIndexIntermediate, RightIndexDistal,
    RightMiddleProximal, RightMiddleIntermediate, RightMiddleDistal,
    RightRingProximal, RightRingIntermediate, RightRingDistal,
    RightLittleProximal, RightLittleIntermediate, RightLittleDistal,
    Count
};
constexpr int kHumanBoneCount = int(HB::Count);
const char* humanBoneName(HB b);           // VRM 1.0 camelCase name
int humanBoneFromName(const std::string&);  // accepts VRM 0.x and 1.0 names, -1 if unknown
HB humanBoneParent(HB b);                   // nearest humanoid ancestor in the standard hierarchy (Hips -> Hips)

struct Bone {
    std::string name;
    int parent = -1;
    Xform restLocal;   // rest pose relative to parent
    Xform restGlobal;  // rest pose in model space
    int human = -1;    // HB index or -1
};

struct Vertex {
    Vec3 pos;
    Vec3 normal;
    float uv[2] = {0, 0};
    uint16_t joints[4] = {0, 0, 0, 0};
    float weights[4] = {1, 0, 0, 0};
};

struct MorphDelta {
    uint32_t vertex;
    Vec3 dpos;
    Vec3 dnormal;
};

struct Morph {
    std::string name;   // "<mesh>/<target>"
    std::vector<MorphDelta> deltas;
};

enum class AlphaMode : int { Opaque = 0, Mask = 1, Blend = 2 };

struct Material {
    std::string name;
    float baseColor[4] = {1, 1, 1, 1};
    float shadeColor[3] = {0.8f, 0.8f, 0.8f};
    float emissive[3] = {0, 0, 0};
    float rimColor[3] = {0, 0, 0};
    float rimPower = 5.0f;
    float shadeShift = 0.0f;    // -1..1, MToon shading shift
    float shadeToony = 0.9f;    // 0..1, MToon toony factor
    float outlineWidth = 0.0f;  // metres (model space, before scaling)
    float outlineColor[3] = {0, 0, 0};
    int baseTex = -1, shadeTex = -1, emissiveTex = -1;  // indices into Avatar::images
    AlphaMode alphaMode = AlphaMode::Opaque;
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    bool unlit = false;
    int renderQueue = 0;  // ordering hint inside the transparent pass
};

struct Primitive {
    int material = 0;
    uint32_t indexStart = 0;
    uint32_t indexCount = 0;
    std::string meshName;
    int node = -1;
};

struct Image {
    std::string name;
    std::string mime;
    std::vector<uint8_t> bytes;  // encoded PNG / JPEG, decoded by the renderer
};

struct ExpressionBind {
    int morph;
    float weight;  // 0..1
};

struct SpringJoint {
    int bone = -1;
    Vec3 tailLocal;  // tail position in the bone's local space (child bone or virtual tail)
    float hitRadius = 0.02f;
    float stiffness = 1.0f;
    float gravityPower = 0.0f;
    Vec3 gravityDir{0, -1, 0};
    float drag = 0.4f;
};

struct SpringCollider {
    int bone = -1;
    Vec3 offset;
    Vec3 tail;  // == offset for spheres
    float radius = 0.0f;
    bool capsule = false;
};

struct SpringChain {
    std::vector<SpringJoint> joints;  // parent-first
    std::vector<int> colliders;       // indices into Avatar::colliders
};

// VRMC_node_constraint (VRM 1.0): twist/aim helper bones used by VRoid Studio.
struct NodeConstraint {
    enum Type { Rotation, Roll, Aim } type = Rotation;
    int dst = -1, src = -1;
    Vec3 axis{1, 0, 0};  // roll axis / aim axis in the destination's local space
    float weight = 1.0f;
};

struct Avatar {
    std::string title;
    int vrmVersion = 0;  // 0 or 1
    std::vector<Bone> bones;
    std::vector<int> boneOrder;                 // parent-first traversal order
    std::array<int, kHumanBoneCount> human{};   // HB -> bone index (-1)
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Primitive> primitives;
    std::vector<Material> materials;
    std::vector<Image> images;
    std::vector<Morph> morphs;
    std::map<std::string, std::vector<ExpressionBind>> expressions;  // VRM 1.0 preset names
    std::vector<SpringChain> springs;
    std::vector<SpringCollider> colliders;
    std::vector<NodeConstraint> constraints;  // parent-first order
    Vec3 boundsMin, boundsMax;

    int humanBone(HB b) const { return human[int(b)]; }
    // Recompute restGlobal/bounds after editing restLocal (used by basis conversion).
    void recomputeRestGlobals();
    // Apply a basis change (rows of an orthonormal 3x3 matrix, possibly a
    // reflection) and uniform scale to the whole avatar: skeleton, vertices,
    // morphs, spring parameters. Reflections flip triangle winding.
    void transformBasis(const float basis[9], float scale);
    // Rotate/translate the whole avatar rigidly (root-level transform).
    void transformRigid(const Xform& x);
    void scaleUniform(float s);
    std::vector<std::string> materialNames() const;
};

// Loads a .vrm file. Returns false and fills `error` on failure.
// Evaluates node constraints on animated global transforms (in place).
void applyNodeConstraints(const Avatar& avatar, std::vector<Xform>& globals);

bool loadVrmFile(const std::string& path, Avatar& out, std::string& error);
bool loadVrmMemory(const std::vector<uint8_t>& glb, Avatar& out, std::string& error);

}  // namespace i2v
