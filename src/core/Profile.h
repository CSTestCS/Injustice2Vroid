// Per-avatar settings the player edits: material adjustments and clothing
// items that can be lost. Stored next to the .vrm as "<name>.profile.json".
// Also contains the round-loss -> clothing removal logic.
#pragma once
#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "Avatar.h"
#include "Json.h"

namespace i2v {

struct MaterialSettings {
    bool visible = true;
    float baseColor[4] = {1, 1, 1, 1};
    float shadeColor[3] = {0.8f, 0.8f, 0.8f};
    float emissive[3] = {0, 0, 0};
    float emissiveStrength = 1.0f;
    float rimColor[3] = {0, 0, 0};
    float rimPower = 5.0f;
    float shadeShift = 0.0f;
    float shadeToony = 0.9f;
    float outlineWidth = 0.0f;  // metres on the unscaled avatar
    float outlineColor[3] = {0, 0, 0};
    float alphaCutoff = 0.5f;
    bool doubleSided = false;

    static MaterialSettings fromMaterial(const Material& m);
    Json toJson() const;
    void fromJson(const Json& j);  // only fields present are changed
};

struct ClothingItem {
    std::string name;
    std::vector<std::string> materials;  // material names hidden together
};

struct AvatarProfile {
    int version = 1;
    float scale = 1.0f;          // extra uniform scale on top of height match
    bool footIK = true;
    bool springBones = true;
    float visemeGain = 1.0f;
    bool blink = true;
    std::map<std::string, MaterialSettings> materials;
    std::vector<ClothingItem> clothing;

    // Adds default settings for any material missing from the profile.
    void syncWithAvatar(const Avatar& original);
    // If no clothing items are defined, suggest some from VRoid material names
    // (e.g. "..._Tops_01_CLOTH", "Shoes", "Accessory").
    void suggestClothing(const Avatar& original);

    Json toJson() const;
    static AvatarProfile fromJson(const Json& j);
    bool save(const std::string& path, std::string& err) const;
    static bool load(const std::string& path, AvatarProfile& out, std::string& err);
};

std::string profilePathFor(const std::string& vrmPath);

// Tracks clothing that has been lost during the current match for one player.
class ClothingState {
public:
    void reset(size_t itemCount);
    // Hides one random still-visible item. Returns its index or -1 if none left.
    int loseRandomItem(std::mt19937& rng);
    bool hidden(size_t item) const { return item < hidden_.size() && hidden_[item]; }
    void setHidden(size_t item, bool h) { if (item < hidden_.size()) hidden_[item] = h; }
    size_t visibleCount() const;
    size_t size() const { return hidden_.size(); }
    // Material visibility mask: true = material hidden by lost clothing.
    std::vector<bool> hiddenMaterials(const AvatarProfile& p, const std::vector<std::string>& materialNames) const;

private:
    std::vector<bool> hidden_;
};

// Turns per-frame match state into "round lost" / "new match" events.
// `roundsLost` is however the adapter measures losses (health bars depleted
// in Injustice 2, or rounds in round-based modes).
class RoundTracker {
public:
    enum class Event { None, RoundLost, NewMatch };
    Event update(bool inMatch, int roundsLost);
    void reset() { last_ = -1; wasInMatch_ = false; }

private:
    int last_ = -1;
    bool wasInMatch_ = false;
};

}  // namespace i2v
