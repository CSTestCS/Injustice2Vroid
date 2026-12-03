// Maps VRM humanoid bones onto the game character's skeleton by bone name.
//
// The game's internal bone naming is not documented, so mapping is heuristic:
// names are tokenised (camelCase, separators, Biped "Bip01 L ..." style),
// side tokens (L/Left/R/Right) are detected, and the remainder is matched
// against alias lists. The spine and finger chains are resolved structurally
// (by walking parents/children), which makes them independent of numbering.
// Players can override any entry in bonemap.json or in the in-game editor.
#pragma once
#include <string>
#include <vector>

#include "Json.h"
#include "Retarget.h"

namespace i2v {

enum class Side { None, Left, Right };

struct BoneNameInfo {
    Side side = Side::None;
    std::string body;  // lower-case, side and noise tokens removed, e.g. "upperarm", "spine2"
};
BoneNameInfo analyseBoneName(const std::string& name);

HumanMap autoMapBones(const std::vector<std::string>& names, const std::vector<int>& parents);

// overrides: { "leftUpperArm": "L_UpperArm", "jaw": "" (unmap), ... }
void applyBoneOverrides(HumanMap& map, const std::vector<std::string>& names, const Json& overrides);

}  // namespace i2v
