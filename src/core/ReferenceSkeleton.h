// A generic humanoid reference skeleton in Unreal space (Z up, X forward, cm,
// A-pose). Used for the in-game preview window when the game adapter cannot
// provide the character's real skeleton, and by the unit tests.
#pragma once
#include <vector>

#include "Retarget.h"

namespace i2v {

GameSkeleton makeReferenceSkeleton(float heightCm = 180.0f);

// Simple procedural idle animation on the reference skeleton (breathing,
// slight sway, fighting-stance arms) so the preview isn't a frozen statue.
std::vector<Xform> referenceIdlePose(const GameSkeleton& ref, float timeSeconds, float talk = 0.0f);

}  // namespace i2v
