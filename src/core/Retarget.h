// Transfers the game character's animation onto a VRM avatar.
//
// Design goals (from the mod spec):
//  * The avatar inherits the game character's animation.
//  * The avatar is scaled to the character's height *uniformly* - bone lengths
//    keep the avatar's own proportions, so nothing is stretched.
//
// How: only world-space *rotation deltas* are transferred per humanoid bone
//   W_avatar(b) = G_anim(b) * G_rest(b)^-1 * A(b) * V_rest(b)
// where A(b) aligns the avatar's rest bone direction with the game's rest bone
// direction (fixes A-pose vs T-pose differences). Translations come from the
// avatar's own skeleton, except for the hips, whose motion is copied (vertical
// part scaled by leg-length ratio). Optional two-bone foot IK keeps the feet
// planted where the game character's feet are.
//
// Everything here works in the *game's* component space: call
// Avatar::transformBasis() first to convert the VRM from glTF (Y-up, metres)
// into the game's basis and units.
#pragma once
#include <array>
#include <string>
#include <vector>

#include "Avatar.h"
#include "Math.h"

namespace i2v {

struct GameSkeleton {
    std::vector<std::string> names;
    std::vector<int> parents;
    std::vector<Xform> restGlobal;  // component space reference pose
};

using HumanMap = std::array<int, kHumanBoneCount>;  // HB -> game bone index or -1

struct RetargetOptions {
    float userScale = 1.0f;   // extra uniform scale on top of the height match
    bool footIK = true;
    Vec3 up{0, 0, 1};         // game up axis (Unreal: +Z)
};

struct FitReport {
    float scale = 1.0f;        // uniform scale applied to the avatar
    float avatarHeight = 0;    // head-to-ankle height before scaling (game units)
    float gameHeight = 0;      // head-to-ankle height of the game character
    float legRatio = 1.0f;     // avatar hip height / game hip height (after scaling)
    int mappedBones = 0;
};

class Retargeter {
public:
    // Fits the avatar to the game skeleton: uniform height scale, facing and
    // placement. Modifies `avatar` in place (rest pose). Keeps a pointer to it.
    bool setup(Avatar& avatar, const GameSkeleton& game, const HumanMap& map, const RetargetOptions& opt,
               FitReport& report, std::string& error);

    // Computes the avatar's global bone transforms (component space) for the
    // given game pose (component-space globals, same indexing as GameSkeleton).
    void solve(const std::vector<Xform>& gamePose, std::vector<Xform>& avatarGlobals);

    const Avatar* avatar() const { return av_; }

private:
    void propagate(std::vector<Xform>& G, int fromBone) const;
    void solveLegIK(std::vector<Xform>& G, HB upper, HB lower, HB foot, const Vec3& target);

    Avatar* av_ = nullptr;
    GameSkeleton game_;
    HumanMap map_{};
    RetargetOptions opt_;
    std::vector<int> avatarHuman_;      // avatar bone -> HB or -1 (only when mapped in game)
    std::vector<Quat> align_;           // per avatar bone: A(b) (identity when unused)
    std::vector<Quat> worldRot_;        // scratch: target world rotation per avatar bone
    std::vector<char> hasWorldRot_;
    std::vector<std::vector<int>> children_;
    float legRatio_ = 1.0f;
    Vec3 alignedFoot_[2];  // feet positions in the aligned reference pose
    int gameHips_ = -1, avHips_ = -1;
};

// Utility used by setup and tests: head-to-ankle height along `up`.
float skeletonHeight(const Vec3& head, const Vec3& leftAnkle, const Vec3& rightAnkle, const Vec3& up);

// ------------------------------------------------------------------ springs
// VRM spring bone (hair / skirt / accessory) simulation, after UniVRM's logic.
class SpringBoneSim {
public:
    void reset(const Avatar& avatar);
    // `globals` are component-space; `toWorld` moves them into world space so the
    // simulation reacts to the character moving through the stage.
    void update(const Avatar& avatar, std::vector<Xform>& globals, const Xform& toWorld, float dt);
    bool enabled = true;

private:
    struct State { Vec3 cur, prev; bool init = false; };
    std::vector<std::vector<State>> state_;
    Vec3 lastRoot_;
    bool haveRoot_ = false;
};

}  // namespace i2v
