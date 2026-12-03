#include "Profile.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace i2v {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

}  // namespace

MaterialSettings MaterialSettings::fromMaterial(const Material& m) {
    MaterialSettings s;
    std::copy(m.baseColor, m.baseColor + 4, s.baseColor);
    std::copy(m.shadeColor, m.shadeColor + 3, s.shadeColor);
    std::copy(m.emissive, m.emissive + 3, s.emissive);
    std::copy(m.rimColor, m.rimColor + 3, s.rimColor);
    s.rimPower = m.rimPower;
    s.shadeShift = m.shadeShift;
    s.shadeToony = m.shadeToony;
    s.outlineWidth = m.outlineWidth;
    std::copy(m.outlineColor, m.outlineColor + 3, s.outlineColor);
    s.alphaCutoff = m.alphaCutoff;
    s.doubleSided = m.doubleSided;
    return s;
}

Json MaterialSettings::toJson() const {
    Json j = Json::object();
    j.set("visible", visible);
    j.set("baseColor", jsonFromFloats(baseColor, 4));
    j.set("shadeColor", jsonFromFloats(shadeColor, 3));
    j.set("emissive", jsonFromFloats(emissive, 3));
    j.set("emissiveStrength", emissiveStrength);
    j.set("rimColor", jsonFromFloats(rimColor, 3));
    j.set("rimPower", rimPower);
    j.set("shadeShift", shadeShift);
    j.set("shadeToony", shadeToony);
    j.set("outlineWidth", outlineWidth);
    j.set("outlineColor", jsonFromFloats(outlineColor, 3));
    j.set("alphaCutoff", alphaCutoff);
    j.set("doubleSided", doubleSided);
    return j;
}

void MaterialSettings::fromJson(const Json& j) {
    visible = j["visible"].b(visible);
    jsonFloats(j["baseColor"], baseColor, 4);
    jsonFloats(j["shadeColor"], shadeColor, 3);
    jsonFloats(j["emissive"], emissive, 3);
    emissiveStrength = j["emissiveStrength"].f(emissiveStrength);
    jsonFloats(j["rimColor"], rimColor, 3);
    rimPower = j["rimPower"].f(rimPower);
    shadeShift = j["shadeShift"].f(shadeShift);
    shadeToony = j["shadeToony"].f(shadeToony);
    outlineWidth = j["outlineWidth"].f(outlineWidth);
    jsonFloats(j["outlineColor"], outlineColor, 3);
    alphaCutoff = j["alphaCutoff"].f(alphaCutoff);
    doubleSided = j["doubleSided"].b(doubleSided);
}

void AvatarProfile::syncWithAvatar(const Avatar& av) {
    for (auto& m : av.materials)
        if (!materials.count(m.name)) materials[m.name] = MaterialSettings::fromMaterial(m);
}

void AvatarProfile::suggestClothing(const Avatar& av) {
    if (!clothing.empty()) return;
    struct Cat { const char* item; std::vector<const char*> keys; };
    static const std::vector<Cat> cats = {
        {"Accessories", {"accessory", "acce", "glasses", "earring", "necklace", "ribbon"}},
        {"Hat", {"hat", "cap", "helmet", "hood"}},
        {"Jacket", {"jacket", "coat", "outer", "cape", "cloak"}},
        {"Gloves", {"glove", "gauntlet"}},
        {"Top", {"tops", "shirt", "top", "blouse", "onepiece", "dress", "wear"}},
        {"Bottoms", {"bottoms", "pants", "skirt", "shorts", "trouser"}},
        {"Socks", {"socks", "sock", "stocking", "tights"}},
        {"Shoes", {"shoes", "shoe", "boots", "boot", "sneaker"}},
    };
    std::map<std::string, std::vector<std::string>> found;
    std::vector<std::string> order;
    for (auto& m : av.materials) {
        std::string n = lower(m.name);
        if (n.find("skin") != std::string::npos || n.find("face") != std::string::npos ||
            n.find("eye") != std::string::npos || n.find("hair") != std::string::npos ||
            (n.find("body") != std::string::npos && n.find("cloth") == std::string::npos))
            continue;
        for (auto& c : cats) {
            bool hit = false;
            for (auto* k : c.keys) if (n.find(k) != std::string::npos) { hit = true; break; }
            if (!hit) continue;
            if (!found.count(c.item)) order.push_back(c.item);
            found[c.item].push_back(m.name);
            break;
        }
    }
    // Keep a stable, natural order: outer garments first.
    for (auto& c : cats)
        if (found.count(c.item)) clothing.push_back({c.item, found[c.item]});
}

Json AvatarProfile::toJson() const {
    Json j = Json::object();
    j.set("version", version);
    j.set("scale", scale);
    j.set("footIK", footIK);
    j.set("springBones", springBones);
    j.set("visemeGain", visemeGain);
    j.set("blink", blink);
    Json mats = Json::object();
    for (auto& kv : materials) mats.set(kv.first, kv.second.toJson());
    j.set("materials", mats);
    Json cl = Json::array();
    for (auto& c : clothing) {
        Json item = Json::object();
        item.set("name", c.name);
        Json ms = Json::array();
        for (auto& m : c.materials) ms.push(Json(m));
        item.set("materials", ms);
        cl.push(item);
    }
    j.set("clothing", cl);
    return j;
}

AvatarProfile AvatarProfile::fromJson(const Json& j) {
    AvatarProfile p;
    p.version = j["version"].i(1);
    p.scale = j["scale"].f(1.0f);
    if (!(p.scale > 0.05f && p.scale < 20.0f)) p.scale = 1.0f;
    p.footIK = j["footIK"].b(true);
    p.springBones = j["springBones"].b(true);
    p.visemeGain = j["visemeGain"].f(1.0f);
    p.blink = j["blink"].b(true);
    for (auto& kv : j["materials"].members()) {
        MaterialSettings s;
        s.fromJson(kv.second);
        p.materials[kv.first] = s;
    }
    for (auto& c : j["clothing"].items()) {
        ClothingItem item;
        item.name = c["name"].str("Item");
        for (auto& m : c["materials"].items()) item.materials.push_back(m.str());
        p.clothing.push_back(item);
    }
    return p;
}

bool AvatarProfile::save(const std::string& path, std::string& err) const {
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { err = "cannot write " + tmp; return false; }
        f << toJson().dump(2) << "\n";
        if (!f) { err = "write failed for " + tmp; return false; }
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0) { err = "cannot replace " + path; return false; }
    return true;
}

bool AvatarProfile::load(const std::string& path, AvatarProfile& out, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "no profile at " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    try {
        out = fromJson(Json::parse(ss.str()));
    } catch (const std::exception& e) {
        err = path + ": " + e.what();
        return false;
    }
    return true;
}

std::string profilePathFor(const std::string& vrmPath) {
    std::string base = vrmPath;
    size_t dot = base.find_last_of('.');
    size_t slash = base.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base = base.substr(0, dot);
    return base + ".profile.json";
}

// ------------------------------------------------------------------ clothing

void ClothingState::reset(size_t n) { hidden_.assign(n, false); }

size_t ClothingState::visibleCount() const {
    return size_t(std::count(hidden_.begin(), hidden_.end(), false));
}

int ClothingState::loseRandomItem(std::mt19937& rng) {
    std::vector<int> visible;
    for (size_t i = 0; i < hidden_.size(); ++i)
        if (!hidden_[i]) visible.push_back(int(i));
    if (visible.empty()) return -1;
    std::uniform_int_distribution<size_t> d(0, visible.size() - 1);
    int pick = visible[d(rng)];
    hidden_[size_t(pick)] = true;
    return pick;
}

std::vector<bool> ClothingState::hiddenMaterials(const AvatarProfile& p, const std::vector<std::string>& names) const {
    std::vector<bool> out(names.size(), false);
    for (size_t i = 0; i < p.clothing.size() && i < hidden_.size(); ++i) {
        if (!hidden_[i]) continue;
        for (auto& m : p.clothing[i].materials)
            for (size_t k = 0; k < names.size(); ++k)
                if (names[k] == m) out[k] = true;
    }
    return out;
}

RoundTracker::Event RoundTracker::update(bool inMatch, int roundsLost) {
    Event ev = Event::None;
    if (!inMatch) {
        wasInMatch_ = false;
        return ev;
    }
    if (!wasInMatch_) {
        // Entering a fight from menus / loading / a brief state flicker.
        wasInMatch_ = true;
        if (last_ < 0 || roundsLost < last_ || roundsLost == 0) ev = Event::NewMatch;
        else if (roundsLost > last_) ev = Event::RoundLost;
        last_ = roundsLost;
        return ev;
    }
    if (roundsLost > last_) ev = Event::RoundLost;
    else if (roundsLost < last_) ev = Event::NewMatch;  // rematch / reset
    last_ = roundsLost;
    return ev;
}

}  // namespace i2v
