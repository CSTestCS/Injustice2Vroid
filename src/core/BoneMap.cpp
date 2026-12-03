#include "BoneMap.h"

#include <cctype>
#include <set>

namespace i2v {

namespace {

std::vector<std::string> tokenize(const std::string& name) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] { if (!cur.empty()) { out.push_back(cur); cur.clear(); } };
    for (size_t i = 0; i < name.size(); ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!std::isalnum(c)) { flush(); continue; }
        if (!cur.empty()) {
            unsigned char p = (unsigned char)name[i - 1];
            bool lowerToUpper = std::islower(p) && std::isupper(c);
            // "LUpperArm" / "lUpperarm": a single leading side letter followed by a capital.
            bool sideLetter = cur.size() == 1 && (cur[0] == 'l' || cur[0] == 'r' || cur[0] == 'L' || cur[0] == 'R') &&
                              std::isupper(c) && i + 1 < name.size() && std::islower((unsigned char)name[i + 1]);
            if (lowerToUpper || sideLetter) flush();
        }
        cur += char(std::tolower(c));
    }
    flush();
    return out;
}

bool isNoise(const std::string& t) {
    static const std::set<std::string> noise = {"bip", "bone", "bn", "jnt", "joint", "def", "mixamorig", "ctrl", "sk", "b", "c", "cn", "m", "skel", "char", "j", "ik", "fk"};
    if (noise.count(t)) return true;
    if (t.rfind("bip", 0) == 0 && t.size() > 3 && std::isdigit((unsigned char)t[3])) return true;  // bip01, bip001
    return false;
}

int fingerIndex(const std::string& body) {
    if (body.find("thumb") != std::string::npos) return 0;
    if (body.find("index") != std::string::npos || body.find("pointer") != std::string::npos) return 1;
    if (body.find("middle") != std::string::npos) return 2;
    if (body.find("ring") != std::string::npos) return 3;
    if (body.find("pinky") != std::string::npos || body.find("little") != std::string::npos || body.find("pinkie") != std::string::npos)
        return 4;
    if (body.rfind("finger", 0) == 0 && body.size() > 6 && std::isdigit((unsigned char)body[6])) {
        int d = body[6] - '0';
        return d <= 4 ? d : -1;
    }
    return -1;
}

bool isHelper(const std::string& body) {
    for (const char* h : {"twist", "roll", "helper", "adjust", "corrective", "volume", "end", "nub", "tip", "ik", "pole", "target", "weapon", "prop"})
        if (body.find(h) != std::string::npos) return true;
    return false;
}

}  // namespace

BoneNameInfo analyseBoneName(const std::string& name) {
    BoneNameInfo info;
    for (const std::string& t : tokenize(name)) {
        if (t == "l" || t == "left" || t == "lft" || t == "lf") { info.side = Side::Left; continue; }
        if (t == "r" || t == "right" || t == "rt" || t == "rgt") { info.side = Side::Right; continue; }
        if (isNoise(t)) continue;
        std::string tok = t;
        // "LeftArm" style handled by tokeniser; also catch fused prefixes like "leftarm".
        if (tok.rfind("left", 0) == 0 && tok.size() > 4) { info.side = Side::Left; tok = tok.substr(4); }
        else if (tok.rfind("right", 0) == 0 && tok.size() > 5) { info.side = Side::Right; tok = tok.substr(5); }
        info.body += tok;
    }
    return info;
}

HumanMap autoMapBones(const std::vector<std::string>& names, const std::vector<int>& parents) {
    HumanMap map;
    map.fill(-1);
    size_t n = names.size();
    std::vector<BoneNameInfo> info(n);
    for (size_t i = 0; i < n; ++i) info[i] = analyseBoneName(names[i]);

    auto find = [&](Side side, std::initializer_list<const char*> aliases) -> int {
        for (const char* a : aliases)
            for (size_t i = 0; i < n; ++i)
                if (info[i].side == side && info[i].body == a) return int(i);
        return -1;
    };
    auto set = [&](HB b, int idx) { if (idx >= 0) map[size_t(b)] = idx; };

    set(HB::Hips, find(Side::None, {"hips", "pelvis", "hip", "pelvisroot", "cog", "root1"}));
    set(HB::Neck, find(Side::None, {"neck", "neck1", "neck01", "neck0", "necklower"}));
    set(HB::Head, find(Side::None, {"head", "head1", "headtop0", "skull"}));
    set(HB::Jaw, find(Side::None, {"jaw", "jaw1", "lowerjaw", "mandible", "chin"}));

    for (Side s : {Side::Left, Side::Right}) {
        bool L = s == Side::Left;
        set(L ? HB::LeftShoulder : HB::RightShoulder, find(s, {"clavicle", "shoulder", "clav", "collar", "collarbone", "scapula"}));
        set(L ? HB::LeftUpperArm : HB::RightUpperArm, find(s, {"upperarm", "uparm", "armupper", "arm", "humerus", "bicep"}));
        set(L ? HB::LeftLowerArm : HB::RightLowerArm, find(s, {"forearm", "lowerarm", "loarm", "armlower", "elbow", "radius"}));
        set(L ? HB::LeftHand : HB::RightHand, find(s, {"hand", "wrist", "palm"}));
        set(L ? HB::LeftUpperLeg : HB::RightUpperLeg, find(s, {"thigh", "upperleg", "upleg", "legupper", "femur", "hip"}));
        set(L ? HB::LeftLowerLeg : HB::RightLowerLeg, find(s, {"calf", "lowerleg", "shin", "knee", "loleg", "leglower", "leg"}));
        set(L ? HB::LeftFoot : HB::RightFoot, find(s, {"foot", "ankle"}));
        set(L ? HB::LeftToes : HB::RightToes, find(s, {"toe", "toes", "toe0", "toebase", "ball", "toe1"}));
        set(L ? HB::LeftEye : HB::RightEye, find(s, {"eye", "eyeball"}));
    }

    // Spine chain: bones strictly between hips and neck, resolved structurally.
    if (map[size_t(HB::Hips)] >= 0 && map[size_t(HB::Neck)] >= 0) {
        std::vector<int> chain;
        int b = parents[size_t(map[size_t(HB::Neck)])];
        int guard = 0;
        while (b >= 0 && b != map[size_t(HB::Hips)] && guard++ < 64) {
            chain.insert(chain.begin(), b);
            b = parents[size_t(b)];
        }
        if (b == map[size_t(HB::Hips)]) {
            // Ignore helper bones in the chain.
            std::vector<int> c2;
            for (int x : chain) if (!isHelper(info[size_t(x)].body)) c2.push_back(x);
            if (c2.size() >= 1) map[size_t(HB::Spine)] = c2[0];
            if (c2.size() >= 2) map[size_t(HB::Chest)] = c2[1];
            if (c2.size() >= 3) map[size_t(HB::UpperChest)] = c2.back();
        }
    }
    if (map[size_t(HB::Spine)] < 0) set(HB::Spine, find(Side::None, {"spine", "spine1", "spine01", "spine0", "abdomen", "torso"}));
    if (map[size_t(HB::Chest)] < 0) set(HB::Chest, find(Side::None, {"chest", "spine2", "spine02", "ribcage"}));

    // Fingers: root bone of each finger (its parent is not the same finger), then walk children.
    std::vector<std::vector<int>> children(n);
    for (size_t i = 0; i < n; ++i)
        if (parents[i] >= 0 && size_t(parents[i]) < n) children[size_t(parents[i])].push_back(int(i));
    for (Side s : {Side::Left, Side::Right}) {
        int handBone = map[size_t(s == Side::Left ? HB::LeftHand : HB::RightHand)];
        HB base = s == Side::Left ? HB::LeftThumbMetacarpal : HB::RightThumbMetacarpal;
        for (int f = 0; f < 5; ++f) {
            int root = -1;
            for (size_t i = 0; i < n && root < 0; ++i) {
                if (info[i].side != s || fingerIndex(info[i].body) != f || isHelper(info[i].body)) continue;
                int p = parents[i];
                if (p >= 0 && info[size_t(p)].side == s && fingerIndex(info[size_t(p)].body) == f) continue;
                // Prefer fingers that actually hang off the mapped hand (if known).
                if (handBone >= 0) {
                    int a = p, g = 0;
                    while (a >= 0 && a != handBone && g++ < 4) a = parents[size_t(a)];
                    if (a != handBone) continue;
                }
                root = int(i);
            }
            if (root < 0) continue;
            int cur = root;
            for (int seg = 0; seg < 3 && cur >= 0; ++seg) {
                map[size_t(int(base) + f * 3 + seg)] = cur;
                int next = -1;
                for (int c : children[size_t(cur)])
                    if (fingerIndex(info[size_t(c)].body) == f && !isHelper(info[size_t(c)].body)) { next = c; break; }
                cur = next;
            }
        }
    }
    return map;
}

void applyBoneOverrides(HumanMap& map, const std::vector<std::string>& names, const Json& overrides) {
    for (auto& kv : overrides.members()) {
        int h = humanBoneFromName(kv.first);
        if (h < 0) continue;
        const std::string& target = kv.second.str();
        if (target.empty()) { map[size_t(h)] = -1; continue; }
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == target) { map[size_t(h)] = int(i); break; }
    }
}

}  // namespace i2v
