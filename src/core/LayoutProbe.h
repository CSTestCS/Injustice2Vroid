// Heuristics that discover parts of the game's memory layout at runtime, so the
// mod does not depend on every structure offset being known in advance.
//
// Everything here is portable: memory is accessed through a MemReader callback
// (ReadProcessMemory in the game, a byte buffer in the unit tests).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Math.h"
#include "Retarget.h"

namespace i2v {

using MemReader = std::function<bool(uint64_t addr, void* out, size_t size)>;
// Returns the bone name for an FName (index, number), or "" if it is not a valid name.
using NameResolver = std::function<std::string(int32_t index, int32_t number)>;

// Layout of one reference-skeleton bone record (UE3 FMeshBone or similar).
struct RefSkeletonLayout {
    bool ok = false;
    uint64_t object = 0;       // object holding the array
    int64_t arrayField = 0;    // offset of the TArray {data, count, max} in that object
    int stride = 0;            // bytes per bone record
    int name = 0;              // FName {int32 index, int32 number}
    int rotation = -1;         // FQuat x,y,z,w (bone-local)
    int position = -1;         // FVector (bone-local)
    int parent = -1;           // int32 parent index (root: -1 or 0)
    bool conjugateNonRoot = false;
};

// Searches `scanBytes` bytes of each candidate object for a TArray whose
// element count equals `boneCount` (or any plausible count when boneCount <= 0)
// and whose records contain resolvable bone names, a valid parent index and a
// unit quaternion. Returns the first match.
bool probeRefSkeleton(const MemReader& read, const std::vector<uint64_t>& objects, int scanBytes, int boneCount,
                      const NameResolver& names, RefSkeletonLayout& out, std::string& log);

// Reads a skeleton with a known layout. Parent indices are sanitised (a parent
// must precede its child; the root's parent becomes -1).
bool readRefSkeleton(const MemReader& read, const RefSkeletonLayout& layout, const NameResolver& names, GameSkeleton& out,
                     std::vector<Xform>& restLocal, std::string& err);

// Builds rest globals from local transforms. With conjugateNonRoot, every
// non-root rotation is conjugated first (some UE3 tools store them that way).
void buildRestGlobals(const std::vector<int>& parents, const std::vector<Xform>& local, bool conjugateNonRoot,
                      std::vector<Xform>& globals);

// Picks the rotation convention that makes the reference skeleton stand
// upright (bones named "head" clearly above bones named "foot"/"ankle").
// Returns false (no conjugation, the UE3 runtime convention) when undecidable.
bool detectConjugateNonRoot(const std::vector<int>& parents, const std::vector<Xform>& local,
                            const std::vector<std::string>& names, const Vec3& up);

// Searches for the engine's inverse bind matrices (UE3 USkeletalMesh::RefBasesInvMatrix):
// a TArray of `boneCount` row-vector FMatrix (64 bytes) with orthonormal rotation.
// On success `bindGlobal` holds the component-space reference pose they encode.
bool probeBindPose(const MemReader& read, const std::vector<uint64_t>& objects, int scanBytes, int boneCount,
                   std::vector<Xform>& bindGlobal, std::string& log);

// Decides the RefSkeleton rotation convention by comparing both forward-kinematics
// results with the bind pose. Returns false if neither matches.
bool conjugateFromBindPose(const std::vector<int>& parents, const std::vector<Xform>& local,
                           const std::vector<Xform>& bindGlobal, bool& conjugateNonRoot);

// Searches an object for a row-vector FMatrix that looks like a
// local-to-world transform (orthogonal rows of equal length, last column 0,0,0,1).
// Matrices with an identity rotation part and zero translation are skipped.
bool probeLocalToWorld(const MemReader& read, uint64_t object, int scanBytes, int64_t& field);

// True when the bone atoms look like parent-relative (local) transforms rather
// than component-space ones: their translations match the reference skeleton's
// local offsets better than its component-space positions.
bool atomsLookLocal(const std::vector<Xform>& atoms, const std::vector<Xform>& restLocal, const GameSkeleton& skeleton);

// True when the atoms' rotations match the conjugated reference rotations
// better than the raw ones (i.e. atoms and RefSkeleton use opposite conventions).
bool atomsConjugatedVsRef(const std::vector<Xform>& atoms, const std::vector<Xform>& restLocal);

// Forward kinematics: local atoms -> component space (in place).
void localToComponent(const std::vector<int>& parents, bool conjugateNonRoot, std::vector<Xform>& pose);

// Ratio between the pose's bone lengths and the reference skeleton's (1 = same
// size). Used to undo a scale the mod applied to hide the original character.
float poseScaleRatio(const std::vector<Xform>& pose, const GameSkeleton& skeleton);

// Scales the pose's bone positions about the root by `s`.
void scalePose(std::vector<Xform>& pose, float s);

// Reads a signed little-endian displacement of 1, 2 or 4 bytes from `bytes`.
int64_t readDisplacement(const uint8_t* bytes, int size);

}  // namespace i2v
